// Host unit tests for button (button.cpp). Run with tests/run_tests.sh.

#include "button.h"

#include <cstdio>
#include <vector>

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond) check((cond), #cond, __FILE__, __LINE__)

static void check(bool ok, const char* what, const char* file, int line)
{
    ++g_checks;
    if (!ok)
    {
        ++g_failures;
        std::printf("FAIL %s:%d: %s\n", file, line, what);
    }
}

static constexpr uint32_t DEBOUNCE = 30;
static constexpr uint32_t LONG = 3000;
static constexpr uint32_t VERY_LONG = 10000;
static constexpr uint32_t STEP = 5; // main loop period

struct run_result
{
    std::vector<button::event> events;
};

/// Feed a level for a duration, polling every STEP ms; collect the events
static void hold(button& b, bool level, uint32_t& t, uint32_t duration, std::vector<button::event>& out)
{
    for (uint32_t end = t + duration; t < end; t += STEP)
    {
        const button::event e = b.update(level, t);
        if (e != button::event::none)
            out.push_back(e);
    }
}

static void test_idle()
{
    button b(DEBOUNCE, LONG, VERY_LONG);
    std::vector<button::event> ev;
    uint32_t t = 0;
    hold(b, false, t, 10000, ev);
    CHECK(ev.empty());
}

static void test_short_press()
{
    button b(DEBOUNCE, LONG, VERY_LONG);
    std::vector<button::event> ev;
    uint32_t t = 0;
    hold(b, false, t, 100, ev);
    hold(b, true, t, 200, ev);
    CHECK(ev.empty()); // Reported on release, not on press
    hold(b, false, t, 100, ev);
    CHECK(ev.size() == 1 && ev[0] == button::event::short_press);
}

static void test_long_press_reported_while_held()
{
    button b(DEBOUNCE, LONG, VERY_LONG);
    std::vector<button::event> ev;
    uint32_t t = 0;
    hold(b, true, t, LONG + DEBOUNCE + 100, ev);
    CHECK(ev.size() == 1 && ev[0] == button::event::long_press);
    hold(b, true, t, 5000, ev); // Held on: no repeat
    CHECK(ev.size() == 1);
    hold(b, false, t, 100, ev); // Release after a long press: no short press
    CHECK(ev.size() == 1);
}

static void test_bounce_is_ignored()
{
    button b(DEBOUNCE, LONG, VERY_LONG);
    std::vector<button::event> ev;
    uint32_t t = 0;
    // Contact bounce shorter than the debounce time
    for (int i = 0; i < 5; i++)
    {
        hold(b, true, t, 10, ev);
        hold(b, false, t, 10, ev);
    }
    hold(b, false, t, 100, ev);
    CHECK(ev.empty());
}

static void test_bouncy_short_press_counts_once()
{
    button b(DEBOUNCE, LONG, VERY_LONG);
    std::vector<button::event> ev;
    uint32_t t = 0;
    hold(b, true, t, 10, ev);
    hold(b, false, t, 5, ev);
    hold(b, true, t, 300, ev);
    hold(b, false, t, 5, ev);
    hold(b, true, t, 10, ev);
    hold(b, false, t, 100, ev);
    CHECK(ev.size() == 1 && ev[0] == button::event::short_press);
}

static void test_two_presses()
{
    button b(DEBOUNCE, LONG, VERY_LONG);
    std::vector<button::event> ev;
    uint32_t t = 0;
    hold(b, true, t, 200, ev);
    hold(b, false, t, 200, ev);
    hold(b, true, t, LONG + 100, ev);
    hold(b, false, t, 200, ev);
    CHECK(ev.size() == 2 && ev[0] == button::event::short_press && ev[1] == button::event::long_press);
}

static void test_very_long_press_after_long_press()
{
    button b(DEBOUNCE, LONG, VERY_LONG);
    std::vector<button::event> ev;
    uint32_t t = 0;
    hold(b, true, t, LONG + DEBOUNCE + 100, ev);
    CHECK(ev.size() == 1 && ev[0] == button::event::long_press);
    CHECK(b.is_pressed());
    hold(b, true, t, VERY_LONG - LONG - 200, ev); // Just short of the very long press
    CHECK(ev.size() == 1);
    hold(b, true, t, 300, ev);
    CHECK(ev.size() == 2 && ev[1] == button::event::very_long_press);
    hold(b, true, t, 10000, ev); // Held on: no repeat
    CHECK(ev.size() == 2);
    hold(b, false, t, 100, ev); // Release: no short press
    CHECK(ev.size() == 2);
    CHECK(!b.is_pressed());
}

static void test_very_long_press_needs_one_continuous_hold()
{
    button b(DEBOUNCE, LONG, VERY_LONG);
    std::vector<button::event> ev;
    uint32_t t = 0;
    hold(b, true, t, LONG + 500, ev);
    hold(b, false, t, 200, ev);
    hold(b, true, t, LONG + 500, ev); // Two long presses add up past VERY_LONG, but neither is one
    hold(b, false, t, 200, ev);
    CHECK(ev.size() == 2 && ev[0] == button::event::long_press && ev[1] == button::event::long_press);
}

static void test_is_pressed_is_debounced()
{
    button b(DEBOUNCE, LONG, VERY_LONG);
    std::vector<button::event> ev;
    uint32_t t = 0;
    hold(b, true, t, DEBOUNCE - 10, ev);
    CHECK(!b.is_pressed());
    hold(b, true, t, 50, ev);
    CHECK(b.is_pressed());
}

int main()
{
    test_idle();
    test_short_press();
    test_long_press_reported_while_held();
    test_bounce_is_ignored();
    test_bouncy_short_press_counts_once();
    test_two_presses();
    test_very_long_press_after_long_press();
    test_very_long_press_needs_one_continuous_hold();
    test_is_pressed_is_debounced();

    std::printf("button: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
