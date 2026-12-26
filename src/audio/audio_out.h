#pragma once

#include <cstdint>

#include "btstack_audio.h"

/// @brief Audio output: 16-bit stereo I2S from a PIO state machine fed by DMA, exposed to BTstack as its
/// btstack_audio_sink_t. Core 1 only (BTstack's core): the DMA interrupt and the buffer refill run there.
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

    /// Time (ms since boot) a sample last exceeded the signal threshold; 0 if never.
    uint32_t last_signal_ms();

    /// Number of DMA buffers that had to be replaced by silence because no audio was ready.
    uint32_t underrun_count();

    /// Current volume, 0..127 (AVRCP absolute volume).
    uint8_t volume();
}
