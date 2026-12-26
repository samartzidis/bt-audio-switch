#pragma once

#include <cstdint>

/// @brief Decides when the speakers' relay is on. Pure logic with no Pico SDK dependency, so it is host-tested
/// (tests/power_ctrl_test.cpp). Times are milliseconds since boot; intervals survive the 32-bit wrap.
///
/// - Any activity (audio above the silence threshold, or a stream starting) switches the speakers on.
/// - They switch off once there has been no activity for off_delay_ms.
/// - After switching off they stay off for at least min_off_ms, so the relay cannot chatter.
class power_ctrl
{
public:
    struct settings
    {
        uint32_t off_delay_ms;
        uint32_t min_off_ms;
    };

    explicit power_ctrl(settings s);

    /// Audio was heard, or a stream started.
    void on_activity(uint32_t now_ms);

    /// Advance the state machine. Call regularly (every few ms). Returns the relay state.
    bool update(uint32_t now_ms);

    bool is_on() const { return on_; }

private:
    settings settings_;
    bool on_ = false;
    bool has_activity_ = false;   // last_activity_ms_ is valid (cleared once it is older than off_delay_ms)
    uint32_t last_activity_ms_ = 0;
    bool has_off_since_ = false;  // false until the first switch-off: no minimum off time after boot
    uint32_t off_since_ms_ = 0;
};
