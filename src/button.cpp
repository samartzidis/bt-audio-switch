#include "button.h"

button::button(uint32_t debounce_ms, uint32_t long_press_ms, uint32_t very_long_press_ms)
    : debounce_ms_(debounce_ms), long_press_ms_(long_press_ms), very_long_press_ms_(very_long_press_ms)
{
}

button::event button::update(bool raw_pressed, uint32_t now_ms)
{
    if (raw_pressed != raw_)
    {
        raw_ = raw_pressed;
        raw_since_ms_ = now_ms;
    }

    // Debounce: accept a new state once the raw reading has been stable long enough
    if (raw_ != pressed_ && now_ms - raw_since_ms_ >= debounce_ms_)
    {
        pressed_ = raw_;
        if (pressed_)
        {
            pressed_at_ms_ = now_ms;
            long_reported_ = false;
            very_long_reported_ = false;
        }
        else if (!long_reported_)
        {
            return event::short_press;
        }
    }

    if (pressed_)
    {
        const uint32_t held_ms = now_ms - pressed_at_ms_;
        if (!long_reported_ && held_ms >= long_press_ms_)
        {
            long_reported_ = true;
            return event::long_press;
        }
        if (long_reported_ && !very_long_reported_ && held_ms >= very_long_press_ms_)
        {
            very_long_reported_ = true;
            return event::very_long_press;
        }
    }

    return event::none;
}
