#pragma once

#include <cstdint>

#include "settings.h"

// Pin assignments and tunables. Wiring: README.md

// I2S to the PCM5102A. LRCK must be on the pin after BCK (the PIO program drives both as side-set pins).
constexpr unsigned PIN_I2S_BCLK  = 26; // PCM5102A BCK
constexpr unsigned PIN_I2S_LRCLK = PIN_I2S_BCLK + 1; // 27, PCM5102A LCK
constexpr unsigned PIN_I2S_DATA  = 28; // PCM5102A DIN

// Relay module control input (the speakers' mains power)
constexpr unsigned PIN_RELAY = 15;
constexpr bool RELAY_ACTIVE_HIGH = true; // false for modules that switch on when the input is pulled low

// User button: the Pico's BOOTSEL button (read at run time, see bootsel_button.h), or an optional push button
// from PIN_BUTTON to GND (internal pull-up). Either works; both act the same.
//   Single click: pairing window, discoverable for PAIRING_WINDOW_MS even while a source is connected, so a new
//                 device can pair (and, last one wins, take over). Closes early when a new source connects.
//   Long press (3 s):       disconnect the current Bluetooth source. The LED flickers while the button stays held.
//   Held on to 10 s:        forget all pairings (and disconnect); discoverable again for setup. The LED flickers
//                           much faster until the button is released.
constexpr unsigned PIN_BUTTON = 14;
constexpr uint32_t BUTTON_LONG_PRESS_MS = 3000;
constexpr uint32_t BUTTON_VERY_LONG_PRESS_MS = 10000;
constexpr uint32_t PAIRING_WINDOW_MS = 2 * 60 * 1000;

// Bluetooth name. A trailing 00:00:00:00:00:00 would be replaced by BTstack with the board's address.
#define BT_DEVICE_NAME "Audio Switch"

// Preferred device: the first device ever paired, or the one chosen on the settings page (or none; stored in flash,
// cleared by forgetting all pairings). While no source is connected we try to connect to it this often. Not after a
// deliberate disconnect (from that device, or the 3 s button press) until it connects again by itself or the board
// restarts.
constexpr uint32_t RECONNECT_INTERVAL_MS = 30 * 1000;

// Speaker power
constexpr uint32_t POWER_OFF_DELAY_MS = 5 * 60 * 1000; // Power off after this long without audio
constexpr uint32_t POWER_MIN_OFF_MS = 3000;            // Stay off at least this long, so the relay never chatters

// Audio counts as playing while a sample's magnitude exceeds this (32 of 32767 is about -60 dBFS).
// Raise it if the source sends low-level noise instead of digital silence.
constexpr int16_t SIGNAL_THRESHOLD = 32;

// Volume used until the source sets one over AVRCP (0..127). A source that never does (Echo Dot: it scales the
// audio itself) is switched to 127 about 2 s after it starts playing.
constexpr uint8_t DEFAULT_VOLUME = 100;

// true: always play at full scale and leave loudness to the speakers' own volume knobs. The source's volume
// (phone slider, "Alexa, volume down") is still accepted, so the source keeps sending full-scale audio, but it is
// not applied. Only for powered speakers: never with headphones, which would play at full volume.
constexpr bool FIXED_FULL_VOLUME = false;

// Built-in sound presets. The settings page (web/audio-switch.html) changes them and picks one per source; these are the
// starting values and what its "Defaults" goes back to. Names: up to 11 characters. The first must stay flat.
//   Flat:     audio passes through untouched
//   Dialogue: for movies. Less bass covering the voices, more consonants; quiet speech is raised, loud effects turned down
//   Night:    for listening late or quietly. Little deep bass, and an even level: whispers and explosions closer together
//   Music:    a little more bass and treble, which ears miss at low volume. No leveller, so music keeps its dynamics
//   Custom 1 to 3: flat to start with, for the user to fill and rename
// Each has filters (type, Hz, dB, Q) and sliders (dB at 60, 250, 1k, 3k and 10k); the flag says which are used. Both
// sound the same, in Dialogue to within 1 dB.
// The filters' preamp makes room for the largest boost. With the leveller it isn't needed: the leveller and its limiter
// control the level.
constexpr settings::factory_preset SOUND_PRESETS[] = {
    { { "Flat", 0, 0, { }, { } }, false, { } },
    { { "Dialogue", 0, 3,
        { { dsp::band_type::low_shelf, 200, -5, 0.7f },
          { dsp::band_type::peak, 400, -2, 1.0f },
          { dsp::band_type::peak, 3000, 4, 0.8f } },
        { true, -35, 3, 10, -65, 5, 300 } }, // Threshold dB, ratio, boost dB, gate dB, attack ms, release ms
      true, { -5.5f, -3, -0.5f, 4, 0 } },
    { { "Night", 0, 3,
        { { dsp::band_type::low_shelf, 110, -8, 0.7f },
          { dsp::band_type::peak, 250, -2, 0.7f },
          { dsp::band_type::peak, 3000, 3, 0.7f } },
        { true, -35, 5, 12, -65, 5, 300 } },
      true, { -8, -2, 0, 3, 0 } },
    { { "Music", -3.2f, 3,
        { { dsp::band_type::low_shelf, 110, 3.5f, 0.7f },
          { dsp::band_type::peak, 1000, -1, 0.7f },
          { dsp::band_type::high_shelf, 7000, 2, 0.7f } },
        { } },
      true, { 3.5f, 0, -1, 0, 2 } },
    { { "Custom 1", 0, 0, { }, { } }, true, { } },
    { { "Custom 2", 0, 0, { }, { } }, true, { } },
    { { "Custom 3", 0, 0, { }, { } }, true, { } },
};

// Debug builds: print BTstack's own info and error log on the console. Noisy; for diagnosing connection
// problems with a particular source.
constexpr bool BTSTACK_LOG = false;
constexpr bool BTSTACK_PACKET_LOG = false; // Also every HCI packet (very noisy while audio streams)
