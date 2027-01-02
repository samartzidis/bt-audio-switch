#pragma once

#include <cstdint>

/// @brief The USB connection (usb.cpp): with or without the speaker. Core 0 only. What a computer sees of a device is
/// fixed while it is connected, so a change disconnects everything on the port for a moment.
namespace usb
{
    enum class speaker : uint8_t { unknown, off, on };

    /// Right after stdio_init_all(): stay invisible to the computer until task() knows about the speaker
    void wait_for_speaker();
    /// Call often, with what the speaker should be
    void task(speaker wanted, uint32_t now_ms);
}
