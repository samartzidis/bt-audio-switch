#include "power_ctrl.h"

power_ctrl::power_ctrl(settings s)
    : settings_(s)
{
}

void power_ctrl::on_activity(uint32_t now_ms)
{
    has_activity_ = true;
    last_activity_ms_ = now_ms;
}

bool power_ctrl::update(uint32_t now_ms)
{
    // Forget activity once it is too old to matter, so the 32-bit wrap cannot make it look recent again
    if (has_activity_ && now_ms - last_activity_ms_ >= settings_.off_delay_ms)
        has_activity_ = false;

    const bool wanted = has_activity_;

    if (on_ && !wanted)
    {
        on_ = false;
        has_off_since_ = true;
        off_since_ms_ = now_ms;
    }
    else if (!on_ && wanted)
    {
        const bool min_off_elapsed = !has_off_since_ || now_ms - off_since_ms_ >= settings_.min_off_ms;
        if (min_off_elapsed)
            on_ = true;
    }

    return on_;
}
