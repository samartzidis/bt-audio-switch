#pragma once

#include <cstdint>

/// @brief Debounced push button with short, long and very long presses. Pure logic with no Pico SDK dependency,
/// so it is host-tested (tests/button_test.cpp); the caller reads the GPIO.
///
/// A long press is reported once, as soon as the button has been held for long_press_ms (no need to release);
/// held on, a very long press is reported once more at very_long_press_ms. A short press is reported on
/// release, if the press was shorter than long_press_ms.
class button
{
public:
    enum class event { none, short_press, long_press, very_long_press };

    button(uint32_t debounce_ms, uint32_t long_press_ms, uint32_t very_long_press_ms);

    /// Feed the raw button state; call every few ms. Returns the event this call detected, if any.
    event update(bool raw_pressed, uint32_t now_ms);

    /// Debounced state
    bool is_pressed() const { return pressed_; }

private:
    uint32_t debounce_ms_;
    uint32_t long_press_ms_;
    uint32_t very_long_press_ms_;

    bool raw_ = false;            // last raw reading
    uint32_t raw_since_ms_ = 0;   // when the raw reading last changed
    bool pressed_ = false;        // debounced state
    uint32_t pressed_at_ms_ = 0;
    bool long_reported_ = false;
    bool very_long_reported_ = false;
};
