#pragma once

#include <cstdint>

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

// Preferred device: the first device ever paired (stored in flash, cleared by forgetting all pairings). While no
// source is connected we try to connect to it this often. Not after a deliberate disconnect (from that device, or
// the 3 s button press) until it connects again by itself or the board restarts.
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

// Debug builds: print BTstack's own info and error log on the console. Noisy; for diagnosing connection
// problems with a particular source.
constexpr bool BTSTACK_LOG = false;
constexpr bool BTSTACK_PACKET_LOG = false; // Also every HCI packet (very noisy while audio streams)
