#pragma once

#include <cstddef>
#include <cstdint>

#include "usb.h"

/// @brief Bluetooth A2DP sink with AVRCP volume, on BTstack. bt::main() runs the stack on core 1 and also
/// drives audio_out there. Core 0 talks to it only through two queues: events from core 1, requests to it.
namespace bt
{
    enum class event_type : uint8_t
    {
        connected,      // A source connected (A2DP signaling channel up)
        disconnected,   // It disconnected
        stream_started, // The source started streaming
        stream_stopped, // It paused or closed the stream
        audio_signal,   // Audio above the silence threshold is playing (sent at most every SIGNAL_EVENT_INTERVAL_MS)
        volume,         // The source set the volume; value = 0..127
        discoverable,   // value 1: new devices can find and pair with us (nothing paired yet, or pairing window), 0: hidden
        bootsel,        // The BOOTSEL button changed (read every 20 ms on core 1); value 1: pressed, 0: released
    };

    struct event_t
    {
        event_type type;
        uint8_t value;
    };

    constexpr uint32_t SIGNAL_EVENT_INTERVAL_MS = 500;

    /// Call once from core 0, before core 1 starts the Bluetooth stack.
    void init();
    /// Run the Bluetooth stack and the audio output (core 1, blocking).
    void main();

    /// Core 0: take the next event from core 1. Returns false if there is none.
    bool get_event(event_t* ev);

    /// Core 0 requests, carried out on core 1 within about 20 ms. Return false if the request queue is full.
    bool request_disconnect();      // Disconnect the current source
    bool request_pairing_window();  // Be discoverable for PAIRING_WINDOW_MS (otherwise only while nothing is paired)
    bool request_forget_pairings(); // Delete all stored link keys and disconnect the current source
    bool request_status();          // Print the connection and audio state (debug builds)
    bool request_next_preset();     // Use the next sound preset, until a source connects
    bool request_settings(const char* line); // A command from the settings page (settings.h)

    /// Core 0: the reply to a settings command, or nullptr. Call settings_reply_done() after using it; until then the
    /// next command waits.
    constexpr size_t SETTINGS_LINE_SIZE = 80;
    const char* settings_reply();
    void settings_reply_done();

    /// Core 0: whether the computer should see a speaker, a setting. Unknown until it has been loaded.
    usb::speaker usb_speaker();
}
