#include "audio_out.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "pico/stdlib.h"
#include "pico/util/queue.h"
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/irq.h"
#include "hardware/pio.h"
#include "hardware/sync.h"
#include "btstack_run_loop.h"

#include "i2s_out.pio.h"
#include "globals.h"
#include "logger.h"

// How it works
//
// The DMA channel sends one buffer at a time to the PIO TX FIFO and raises DMA_IRQ_1 when done. The interrupt
// starts the next filled buffer, or a buffer of silence if none is ready, so I2S never stops. Buffers are used
// in ring order: the interrupt advances g_play_index, the BTstack run loop (the "fill side") writes at
// g_fill_index. g_filled counts the buffers filled and not yet finished, the one playing included, so
// g_fill_index == (g_play_index + g_filled) % NUM_BUFFERS always holds and a buffer still playing is never
// overwritten. Both sides run on core 1; the fill side changes g_filled with interrupts disabled.
//
// After freeing a buffer the interrupt asks BTstack to poll its data sources, and the data source below
// refills the free buffers from BTstack's playback callback (the A2DP sink's SBC decoder).

namespace audio_out
{
    namespace
    {
        constexpr uint32_t NUM_BUFFERS = 4;
        constexpr uint32_t FRAMES_PER_BUFFER = 256; // 5.8 ms at 44.1 kHz: 23 ms of output buffering in all
        constexpr uint32_t DEFAULT_SAMPLE_RATE = 44100;

        typedef void (*playback_cb_t)(int16_t* buffer, uint16_t num_frames, const btstack_audio_context_t* context);

        // Left, then right, for the DAC: full scale is 2^31.
        // Both must be in RAM, so never const: the DMA reads them continuously, and a DMA read from flash
        // while BTstack writes a link key to flash (at pairing) stalls the bus and hangs the chip.
        constexpr uint32_t SAMPLES_PER_BUFFER = FRAMES_PER_BUFFER * 2;
        int32_t g_buffers[NUM_BUFFERS][SAMPLES_PER_BUFFER];
        int32_t g_silence[SAMPLES_PER_BUFFER] = { };

        PIO g_pio = nullptr;
        uint g_sm = 0;
        int g_dma = -1;
        uint32_t g_sample_rate = DEFAULT_SAMPLE_RATE;
        btstack_data_source_t g_data_source = { };

        // Shared with the DMA interrupt
        volatile uint32_t g_play_index = 0;     // interrupt only
        volatile bool g_playing_buffer = false; // interrupt only: DMA is sending g_buffers[g_play_index], not silence
        volatile uint32_t g_filled = 0;
        volatile bool g_streaming = false;
        volatile uint32_t g_underruns = 0;
        volatile uint32_t g_stalls = 0;

        // Fill side (BTstack run loop)
        uint32_t g_fill_index = 0;
        playback_cb_t g_playback_16_bit = nullptr; // One of these, or none
        playback_t g_playback = nullptr;
        uint8_t g_volume = 127;
        int32_t g_gain_q15 = 32768;        // Of the volume
        float g_loudness = 1;              // Gain of set_loudness()
        float g_preamp_db = 0;             // Of the preset
        int32_t g_output_gain_q15 = 32768; // All together, never above 1
        int16_t g_signal_threshold = 0;
        uint32_t g_last_signal_ms = 0;
        dsp::processor g_dsp;

        // Copying audio for core 0. The queues hand the buffer over: to core 1, and back with the sample rate
        struct capture
        {
            uint32_t* frames;
            size_t count;
        };
        struct captured
        {
            uint32_t sample_rate;
            float cut_db;
        };
        queue_t g_capture_requests;
        queue_t g_captures_done;
        capture g_capture = { };       // In progress, or no frames
        size_t g_capture_position = 0;

        #ifdef USE_DEBUG_CONSOLE
            uint32_t g_fill_count = 0;
            uint64_t g_fill_total_us = 0;
            uint32_t g_fill_longest_us = 0;
        #endif

        void __isr __not_in_flash_func(dma_irq_handler)()
        {
            if (!dma_channel_get_irq1_status(g_dma))
                return; // Shared handler: another channel's interrupt
            dma_channel_acknowledge_irq1(g_dma);
            const uint32_t stalled = 1u << (PIO_FDEBUG_TXSTALL_LSB + g_sm);
            if (g_pio->fdebug & stalled) // Since the last time
            {
                g_pio->fdebug = stalled;
                g_stalls = g_stalls + 1;
            }

            if (g_playing_buffer) // The buffer that just finished is free again
            {
                g_play_index = (g_play_index + 1) % NUM_BUFFERS;
                g_filled = g_filled - 1;
            }

            if (!g_streaming) // Stream stopped: drop what is queued (keeps the ring invariant)
            {
                g_play_index = (g_play_index + g_filled) % NUM_BUFFERS;
                g_filled = 0;
            }

            const int32_t* next = g_silence;
            g_playing_buffer = g_filled > 0;
            if (g_playing_buffer)
                next = g_buffers[g_play_index];
            else if (g_streaming)
                g_underruns = g_underruns + 1;

            dma_channel_transfer_from_buffer_now(g_dma, next, SAMPLES_PER_BUFFER);

            if (g_streaming)
                btstack_run_loop_poll_data_sources_from_irq();
        }

        void set_sample_rate(uint32_t sample_rate)
        {
            // A whole number of system clock cycles per frame, so that all frames are equally long: otherwise the DAC's
            // clock has jitter. Less than 0.02 % off; the sources follow.
            const uint32_t frame_cycles = (clock_get_hz(clk_sys) + sample_rate / 2) / sample_rate;
            // Two PIO cycles per bit clock, 64 bit clocks per frame. 16.8 fixed-point divider.
            const uint32_t divider = frame_cycles * 256 / 128;
            pio_sm_set_clkdiv_int_frac8(g_pio, g_sm, divider >> 8u, divider & 0xffu);
            g_sample_rate = sample_rate;
        }

        // Volume curve: gain = (volume / 127)^2, i.e. 0 dB at 127, -12 dB at 64, -24 dB at 32, muted at 0
        int32_t gain_q15_for_volume(uint8_t volume)
        {
            const int32_t v = std::min<int32_t>(volume, 127);
            return v * v * 32768 / (127 * 127);
        }

        void update_output_gain()
        {
            g_output_gain_q15 = dsp::output_gain_q15(g_gain_q15 * g_loudness / 32768, g_preamp_db);
        }

        // Note when the source's audio, at the current volume, is not silent. Before the equalizer and leveller, whose
        // boost could otherwise keep the speakers on with noise, and without the loudness, which could switch them off.
        void measure(const int32_t* samples, uint32_t count)
        {
            int32_t peak = 0;
            for (uint32_t i = 0; i < count; i++)
                peak = std::max<int32_t>(peak, std::abs(samples[i]));

            if ((dsp::to_16_bit(peak) * g_gain_q15) >> 15 > g_signal_threshold)
                g_last_signal_ms = to_ms_since_boot(get_absolute_time());
        }

        void copy_for_capture(const int32_t* samples)
        {
            static_assert(CAPTURE_STEP == FRAMES_PER_BUFFER);
            if (g_capture.frames == nullptr)
            {
                if (!queue_try_remove(&g_capture_requests, &g_capture))
                    return;
                g_capture_position = 0;
            }
            for (size_t i = 0; i < CAPTURE_STEP; i++)
                g_capture.frames[g_capture_position + i] = (uint16_t)dsp::to_16_bit(samples[2 * i]) |
                                                           (uint32_t)dsp::to_16_bit(samples[2 * i + 1]) << 16;
            g_capture_position += CAPTURE_STEP;
            if (g_capture_position >= g_capture.count)
            {
                g_capture.frames = nullptr;
                const captured done = { g_sample_rate, std::max(-g_preamp_db, 0.0f) };
                queue_try_add(&g_captures_done, &done); // Never full: at most MAX_CAPTURES are started
            }
        }

        void fill_buffers()
        {
            while (g_streaming && (g_playback != nullptr || g_playback_16_bit != nullptr) && g_filled < NUM_BUFFERS)
            {
                #ifdef USE_DEBUG_CONSOLE
                    const uint32_t start_us = time_us_32();
                #endif

                // The callbacks leave the rest untouched when they run dry
                int32_t* const samples = g_buffers[g_fill_index];
                if (g_playback != nullptr)
                {
                    memset(samples, 0, sizeof(g_buffers[0]));
                    g_playback(samples, FRAMES_PER_BUFFER);
                }
                else
                {
                    static int16_t samples_16_bit[SAMPLES_PER_BUFFER];
                    memset(samples_16_bit, 0, sizeof(samples_16_bit));
                    g_playback_16_bit(samples_16_bit, FRAMES_PER_BUFFER, nullptr);
                    dsp::from_16_bit(samples_16_bit, samples, SAMPLES_PER_BUFFER);
                }
                measure(samples, SAMPLES_PER_BUFFER);
                g_dsp.process(samples, FRAMES_PER_BUFFER);
                copy_for_capture(samples);
                dsp::to_32_bit(samples, SAMPLES_PER_BUFFER, g_output_gain_q15);

                #ifdef USE_DEBUG_CONSOLE
                    const uint32_t fill_us = time_us_32() - start_us;
                    g_fill_count++;
                    g_fill_total_us += fill_us;
                    g_fill_longest_us = std::max(g_fill_longest_us, fill_us);
                #endif

                g_fill_index = (g_fill_index + 1) % NUM_BUFFERS;
                const uint32_t irq = save_and_disable_interrupts();
                g_filled = g_filled + 1;
                restore_interrupts(irq);
            }
        }

        void data_source_handler(btstack_data_source_t* ds, btstack_data_source_callback_type_t callback_type)
        {
            if (callback_type == DATA_SOURCE_CALLBACK_POLL)
                fill_buffers();
        }

        void init_playback(uint32_t sample_rate, playback_cb_t playback_16_bit, playback_t playback)
        {
            g_streaming = false;
            g_playback_16_bit = playback_16_bit;
            g_playback = playback;
            if (sample_rate != g_sample_rate)
                set_sample_rate(sample_rate);
            g_dsp.set_sample_rate(sample_rate);
        }

        // btstack_audio_sink_t implementation

        int sink_init(uint8_t channels, uint32_t sample_rate, playback_cb_t playback)
        {
            dbg_print("audio_out: init, %u channels, %lu Hz\n", channels, (unsigned long)sample_rate);
            if (channels != 2)
                return -1; // The A2DP sink always decodes to stereo

            init_playback(sample_rate, playback, nullptr);
            return 0;
        }

        uint32_t sink_get_samplerate()
        {
            return g_sample_rate;
        }

        void sink_set_volume(uint8_t volume)
        {
            g_volume = std::min<uint8_t>(volume, 127);
            g_gain_q15 = gain_q15_for_volume(g_volume);
            update_output_gain();
        }

        void sink_start_stream()
        {
            dbg_print("audio_out: start stream\n");
            g_capture_position = 0; // No mix of old and new audio
            g_streaming = true;
            fill_buffers(); // Queue audio now rather than after the next silence buffer
        }

        void sink_stop_stream()
        {
            dbg_print("audio_out: stop stream (%lu underruns so far)\n", (unsigned long)g_underruns);
            g_streaming = false; // The interrupt drops the queued buffers and keeps sending silence
        }

        void sink_close()
        {
            dbg_print("audio_out: close\n");
            g_streaming = false;
            g_playback = nullptr;
            g_playback_16_bit = nullptr;
        }

        const btstack_audio_sink_t g_sink = {
            sink_init,
            sink_get_samplerate,
            sink_set_volume,
            sink_start_stream,
            sink_stop_stream,
            sink_close,
        };
    }

    bool init(unsigned pin_data, unsigned pin_bclk, int16_t signal_threshold)
    {
        g_signal_threshold = signal_threshold;

        const unsigned pin_lo = std::min(pin_data, pin_bclk);
        const unsigned pin_hi = std::max(pin_data, pin_bclk + 1);
        uint offset = 0;
        if (!pio_claim_free_sm_and_add_program_for_gpio_range(&i2s_out_program, &g_pio, &g_sm, &offset,
                                                              pin_lo, pin_hi - pin_lo + 1, true))
        {
            dbg_print("audio_out: no free PIO state machine\n");
            return false;
        }
        i2s_out_program_init(g_pio, g_sm, offset, pin_data, pin_bclk);
        set_sample_rate(DEFAULT_SAMPLE_RATE);

        g_dma = dma_claim_unused_channel(false);
        if (g_dma < 0)
        {
            dbg_print("audio_out: no free DMA channel\n");
            return false;
        }

        dma_channel_config c = dma_channel_get_default_config(g_dma);
        channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
        channel_config_set_read_increment(&c, true);
        channel_config_set_write_increment(&c, false);
        channel_config_set_dreq(&c, pio_get_dreq(g_pio, g_sm, true));
        dma_channel_configure(g_dma, &c, &g_pio->txf[g_sm], g_silence, SAMPLES_PER_BUFFER, false);

        // The handler runs on the core that enables the interrupt: this one, BTstack's
        dma_channel_set_irq1_enabled(g_dma, true);
        irq_add_shared_handler(DMA_IRQ_1, dma_irq_handler, PICO_SHARED_IRQ_HANDLER_DEFAULT_ORDER_PRIORITY);
        irq_set_enabled(DMA_IRQ_1, true);

        btstack_run_loop_set_data_source_handler(&g_data_source, &data_source_handler);
        btstack_run_loop_enable_data_source_callbacks(&g_data_source, DATA_SOURCE_CALLBACK_POLL);
        btstack_run_loop_add_data_source(&g_data_source);

        sink_set_volume(g_volume);

        dma_channel_start(g_dma);
        g_pio->fdebug = 1u << (PIO_FDEBUG_TXSTALL_LSB + g_sm);
        pio_sm_set_enabled(g_pio, g_sm, true);

        dbg_print("audio_out: I2S running (PIO%u SM%u, DMA %d)\n", pio_get_index(g_pio), g_sm, g_dma);
        return true;
    }

    const btstack_audio_sink_t* sink()
    {
        return &g_sink;
    }

    void init_stream(uint32_t sample_rate, playback_t playback)
    {
        dbg_print("audio_out: init stream, %lu Hz\n", (unsigned long)sample_rate);
        init_playback(sample_rate, nullptr, playback);
    }

    uint32_t last_signal_ms()
    {
        return g_last_signal_ms;
    }

    uint32_t underrun_count()
    {
        return g_underruns;
    }

    uint32_t stall_count()
    {
        return g_stalls;
    }

    uint8_t volume()
    {
        return g_volume;
    }

    void set_loudness(int db)
    {
        g_loudness = std::pow(10.0f, std::min(db, 0) / 20.0f);
        update_output_gain();
    }

    void set_preset(const dsp::preset& preset)
    {
        g_dsp.set_preset(preset);
        g_preamp_db = preset.preamp_db;
        update_output_gain();
    }

    float leveller_gain_db()
    {
        return g_dsp.gain_db();
    }

    void init_capture()
    {
        queue_init(&g_capture_requests, sizeof(capture), MAX_CAPTURES);
        queue_init(&g_captures_done, sizeof(captured), MAX_CAPTURES);
    }

    void start_capture(uint32_t* frames, size_t count)
    {
        const capture wanted = { frames, count };
        queue_try_add(&g_capture_requests, &wanted);
    }

    bool capture_done(uint32_t* sample_rate, float* cut_db)
    {
        captured done;
        if (!queue_try_remove(&g_captures_done, &done))
            return false;
        *sample_rate = done.sample_rate;
        *cut_db = done.cut_db;
        return true;
    }

    #ifdef USE_DEBUG_CONSOLE
        fill_stats get_fill_stats()
        {
            return { g_fill_count, g_fill_count == 0 ? 0 : (uint32_t)(g_fill_total_us / g_fill_count), g_fill_longest_us,
                     (uint32_t)((uint64_t)FRAMES_PER_BUFFER * 1000000 / g_sample_rate) };
        }

        void reset_fill_stats()
        {
            g_fill_count = 0;
            g_fill_total_us = 0;
            g_fill_longest_us = 0;
        }
    #endif
}
