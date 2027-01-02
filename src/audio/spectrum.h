#pragma once

#include <cstddef>
#include <cstdint>

/// @brief The level of the sound in a row of frequency bars, for the moving bars on the settings page. Pure logic with
/// no Pico SDK dependency, so it is host-tested (tests/spectrum_test.cpp).
namespace spectrum
{
    constexpr size_t NUM_FRAMES = 2048; // Per analysis: 46 ms at 44.1 kHz. Tells apart frequencies about 40 Hz apart

    /// Four bars for each slider of the equalizer, with the slider's frequency in their middle
    /// (settings::SLIDERS: 60, 250, 1000, 3000 and 10000 Hz), so the page can draw them right above the sliders.
    constexpr size_t NUM_BARS = 20;
    constexpr uint16_t EDGES_HZ[NUM_BARS + 1] = {
        29, 42, 60, 86, 122, 175, 250, 354, 500, 707, 1000, 1316, 1732, 2280, 3000, 4054, 5477, 7401, 10000, 13512, 18257
    };

    constexpr int FLOOR_DB = -90; // Silence, and anything quieter

    /// Analyse NUM_FRAMES of audio. `work` has room for 2 * NUM_FRAMES words; the audio is in its second half, one
    /// frame per word (16-bit left, then right), and gets overwritten. The result is the level of each bar in dB, both
    /// channels together: 0 for a sine wave at full scale in both. `cut_db` is added: how much the audio was turned down.
    /// Takes a few milliseconds on the RP2040.
    void analyse(int32_t* work, uint32_t sample_rate, int8_t* bars_db, float cut_db = 0);
}
