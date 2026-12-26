#pragma once

/// @brief The Pico's BOOTSEL button, read at run time as the user button.
///
/// The button shares the flash chip-select line, so reading it means briefly cutting off flash: core 0 is paused
/// through the multicore lockout and core 1's interrupts are disabled for about 40 us. Call only from core 1
/// (bt's 20 ms timer). Only core 1 ever pauses core 0 (here and in BTstack's flash writes), so the two can't
/// deadlock; core 0 must have called multicore_lockout_victim_init().
namespace bootsel_button
{
    bool pressed();
}
