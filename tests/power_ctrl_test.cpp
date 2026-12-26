// Host unit tests for power_ctrl (power_ctrl.cpp). Run with tests/run_tests.sh.

#include "power_ctrl.h"

#include <cstdio>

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

static constexpr uint32_t OFF_DELAY = 300000; // 5 minutes
static constexpr uint32_t MIN_OFF = 3000;

static power_ctrl make()
{
    return power_ctrl({ OFF_DELAY, MIN_OFF });
}

static void test_starts_off()
{
    power_ctrl p = make();
    CHECK(!p.update(0));
    CHECK(!p.update(1000000));
    CHECK(!p.is_on());
}

static void test_activity_switches_on_at_once_after_boot()
{
    power_ctrl p = make();
    p.on_activity(100);
    CHECK(p.update(100)); // No minimum off time before the first switch-off
}

static void test_off_after_delay_without_activity()
{
    power_ctrl p = make();
    p.on_activity(1000);
    CHECK(p.update(1000));
    CHECK(p.update(1000 + OFF_DELAY - 1));
    CHECK(!p.update(1000 + OFF_DELAY));
}

static void test_activity_extends_on_time()
{
    power_ctrl p = make();
    p.on_activity(0);
    p.update(0);
    for (uint32_t t = 0; t <= 3 * OFF_DELAY; t += 500) // Audio every 500 ms for 15 minutes
    {
        p.on_activity(t);
        CHECK(p.update(t));
    }
    const uint32_t last = 3 * OFF_DELAY;
    CHECK(p.update(last + OFF_DELAY - 1));
    CHECK(!p.update(last + OFF_DELAY));
}

static void test_minimum_off_time()
{
    power_ctrl p = make();
    p.on_activity(0);
    p.update(0);
    const uint32_t off_at = OFF_DELAY;
    CHECK(!p.update(off_at));

    p.on_activity(off_at + 100); // Audio right after switching off
    CHECK(!p.update(off_at + 100));
    CHECK(!p.update(off_at + MIN_OFF - 1));
    CHECK(p.update(off_at + MIN_OFF)); // Comes on once the minimum off time has passed
}

static void test_activity_during_min_off_that_expires_is_ignored()
{
    // Off delay shorter than the minimum off time: activity can expire before the relay may switch
    power_ctrl p({ 1000, 3000 });
    p.on_activity(0);
    CHECK(p.update(0));
    CHECK(!p.update(1000));
    p.on_activity(1100);
    CHECK(!p.update(1100));
    CHECK(!p.update(2100)); // Activity expired at 2100
    CHECK(!p.update(4000)); // Minimum off time over, but nothing recent
}

static void test_wraparound()
{
    power_ctrl p = make();
    const uint32_t start = 0xFFFFFFFFu - 1000; // 1 s before the 32-bit millisecond counter wraps
    p.on_activity(start);
    CHECK(p.update(start));
    CHECK(p.update(start + 2000)); // After the wrap
    CHECK(p.update(start + OFF_DELAY - 1));
    CHECK(!p.update(start + OFF_DELAY));
}

static void test_old_activity_does_not_return_after_wrap()
{
    power_ctrl p = make();
    p.on_activity(1000);
    p.update(1000);
    // Polled regularly: the activity expires and is forgotten
    for (uint64_t t = 1000; t <= 1000 + (uint64_t)OFF_DELAY + MIN_OFF; t += 1000)
        p.update((uint32_t)t);
    CHECK(!p.is_on());
    // 2^32 ms later the same counter value comes round again
    CHECK(!p.update(1000));
    CHECK(!p.update(2000));
}

int main()
{
    test_starts_off();
    test_activity_switches_on_at_once_after_boot();
    test_off_after_delay_without_activity();
    test_activity_extends_on_time();
    test_minimum_off_time();
    test_activity_during_min_off_that_expires_is_ignored();
    test_wraparound();
    test_old_activity_does_not_return_after_wrap();

    std::printf("power_ctrl: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
