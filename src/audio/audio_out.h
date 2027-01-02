#pragma once

#include <cstddef>
#include <cstdint>

#include "btstack_audio.h"

#include "audio/dsp.h"

/// @brief Audio output: 32-bit stereo I2S from a PIO state machine fed by DMA, exposed to BTstack as its
/// btstack_audio_sink_t. Core 1 only (BTstack's core), except for the capture functions: the DMA interrupt and the
/// buffer refill run there.
///
/// I2S runs continuously from init(), sending silence whenever there is no stream, so the DAC never loses
/// its clocks (a PCM5102A pops when they stop and start).
namespace audio_out
{
    /// Claim a PIO state machine and a DMA channel and start sending silence at 44.1 kHz.
    /// Call on core 1 after cyw43_arch_init() (it registers a BTstack data source). LRCLK is pin_bclk + 1.
    bool init(unsigned pin_data, unsigned pin_bclk, int16_t signal_threshold);

    /// The sink to pass to btstack_audio_sink_set_instance().
    const btstack_audio_sink_t* sink();

    /// Like the sink's init(), for a source with more than 16 bits: samples as in dsp.h, left and right. The callback
    /// leaves what it has no audio for untouched, which is silent.
    typedef void (*playback_t)(int32_t* samples, size_t num_frames);
    void init_stream(uint32_t sample_rate, playback_t playback);

    /// Time (ms since boot) a sample last exceeded the signal threshold; 0 if never.
    uint32_t last_signal_ms();

    /// Number of DMA buffers that had to be replaced by silence because no audio was ready.
    uint32_t underrun_count();

    /// Times the next DMA buffer came too late, so that the DAC's clocks stood still for a moment. For measurements.
    uint32_t stall_count();

    /// Current volume, 0..127 (AVRCP absolute volume).
    uint8_t volume();

    /// Turn the source down by this much (dB, 0 or less), besides the volume. Silence detection doesn't count it.
    void set_loudness(int db);

    /// Equalizer and leveller settings, applied before the volume. From the BTstack run loop, also while playing.
    void set_preset(const dsp::preset& preset);

    /// Gain of the leveller and limiter at this moment, in dB.
    float leveller_gain_db();

    /// Core 0: a copy of the audio as it is played, before the volume, for the frequency bars on the settings page.
    /// Call init_capture() before core 1 starts.
    constexpr size_t CAPTURE_STEP = 256; // Frames
    constexpr size_t MAX_CAPTURES = 2;   // At a time: the next one continues without a gap
    void init_capture();
    /// Fill `frames` (left in the low half, right in the high half) with the next `count` frames, a multiple of
    /// CAPTURE_STEP. The buffer belongs to core 1 until capture_done(). Captures are done in the order they were started.
    void start_capture(uint32_t* frames, size_t count);
    /// True once for each complete capture. It waits as long as nothing plays.
    /// `cut_db` is how much the preset's preamp turned it down, which the volume makes up for (dsp::output_gain_q15()).
    bool capture_done(uint32_t* sample_rate, float* cut_db);

    #ifdef USE_DEBUG_CONSOLE
        /// Time taken to fill output buffers (SBC decoding, resampling, volume), interrupts included.
        struct fill_stats
        {
            uint32_t buffers;
            uint32_t average_us;
            uint32_t longest_us;
            uint32_t buffer_us; // Playing time of one buffer: the time available to fill it
        };
        fill_stats get_fill_stats();
        void reset_fill_stats();
    #endif
}
