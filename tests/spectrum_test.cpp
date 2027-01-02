// Host unit tests for the frequency bars (audio/spectrum.cpp). Run with tests/run_tests.sh.

#include "audio/spectrum.h"
#include "settings.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond) check((cond), #cond, __LINE__)
#define CHECK_NEAR(value, expected, tolerance) check_near((value), (expected), (tolerance), #value, __LINE__)

static void check(bool ok, const char* what, int line)
{
    ++g_checks;
    if (!ok)
    {
        ++g_failures;
        std::printf("FAIL %s:%d: %s\n", __FILE__, line, what);
    }
}

static void check_near(double value, double expected, double tolerance, const char* what, int line)
{
    ++g_checks;
    if (!(std::fabs(value - expected) <= tolerance))
    {
        ++g_failures;
        std::printf("FAIL %s:%d: %s is %.3f, expected %.3f +- %.3f\n", __FILE__, line, what, value, expected, tolerance);
    }
}

using namespace spectrum;
using bars = std::array<int8_t, NUM_BARS>;
static constexpr double PI = 3.14159265358979323846;

static bars analysed(const std::function<double(int)>& left, const std::function<double(int)>& right, uint32_t rate = 44100, float cut_db = 0)
{
    static int32_t work[2 * NUM_FRAMES];
    std::fill(std::begin(work), std::end(work), 0x5a5a5a5a); // Left over from before
    const auto sample = [](double v) { return (uint32_t)(uint16_t)(int16_t)std::lround(std::clamp(v, -32768.0, 32767.0)); };
    for (size_t i = 0; i < NUM_FRAMES; i++)
        work[NUM_FRAMES + i] = (int32_t)(sample(left((int)i)) | sample(right((int)i)) << 16);
    bars result;
    analyse(work, rate, result.data(), cut_db);
    return result;
}

static std::function<double(int)> sine(double frequency, double db, double rate = 44100, double phase = 0.7)
{
    return [=](int i) { return 32768 * std::pow(10, db / 20) * std::sin(2 * PI * frequency * i / rate + phase); };
}

static double silence(int) { return 0; }

static double centre(size_t bar) { return std::sqrt((double)EDGES_HZ[bar] * EDGES_HZ[bar + 1]); }

static size_t highest(const bars& b) { return (size_t)(std::max_element(b.begin(), b.end()) - b.begin()); }

static void test_edges_match_the_sliders()
{
    // Four bars per slider, evenly spaced between the sliders' frequencies, as the page draws them
    CHECK(NUM_BARS == 4 * settings::NUM_SLIDERS);
    for (size_t i = 0; i <= NUM_BARS; i++)
    {
        const double position = i / 4.0 - 0.5;
        const int slider = std::clamp((int)std::floor(position), 0, (int)settings::NUM_SLIDERS - 2);
        const double low = settings::SLIDERS[slider].label_hz, high = settings::SLIDERS[slider + 1].label_hz;
        CHECK_NEAR(EDGES_HZ[i], low * std::pow(high / low, position - slider), 0.51);
    }
}

static void test_silence()
{
    for (const int8_t bar : analysed(silence, silence))
        CHECK(bar == FLOOR_DB);
    for (const int8_t bar : analysed([](int) { return 1; }, [](int) { return -1; })) // Next to nothing
        CHECK(bar <= -80);
}

static void test_tones()
{
    for (const uint32_t rate : { 44100u, 48000u })
    {
        for (size_t bar = 0; bar < NUM_BARS; bar++)
        {
            for (const double level : { 0.0, -20.0, -50.0 })
            {
                const auto tone = sine(centre(bar), level, rate);
                const bars b = analysed(tone, tone, rate);
                CHECK(std::abs((int)highest(b) - (int)bar) <= (bar < 3 ? 1 : 0)); // The lowest are narrower than the analysis can tell
                if (bar >= 6)
                    CHECK_NEAR(b[bar], level, 1.1);
                else
                    CHECK(b[bar] <= level + 1 && b[bar] >= level - 8);
                for (size_t other = 0; other < NUM_BARS; other++) // Nothing elsewhere
                    if (other > bar + 3 || other + 3 < bar)
                        CHECK(b[other] <= std::max(level - (bar < 3 ? 45 : 55), -78.0)); // Less far apart at the bottom
            }
        }
    }
}

static void test_channels()
{
    const auto tone = sine(1140, -10);
    const bars both = analysed(tone, tone), left = analysed(tone, silence), right = analysed(silence, tone);
    const auto inverted = [&](int i) { return -tone(i); };
    CHECK_NEAR(both[10], -10, 1);
    CHECK_NEAR(left[10], -13, 1);
    CHECK(left == right);
    CHECK_NEAR(analysed(tone, inverted)[10], -10, 1); // Not lost when the channels cancel out
    const bars different = analysed(sine(1140, -10), sine(5000, -30));
    CHECK_NEAR(different[10], -13, 1);
    CHECK_NEAR(different[15], -33, 1);
}

static void test_loudest_sound()
{
    // Full-scale square waves and the lowest value everywhere: nothing overflows (the sanitizer watches), levels stay sane
    for (const int period : { 2, 3, 8, 100, 1024 })
    {
        const auto square = [=](int i) { return i % period < period / 2 ? 32767.0 : -32768.0; };
        const auto shifted = [=](int i) { return square(i + period / 4); };
        for (const int8_t bar : analysed(square, square))
            CHECK(bar <= 4);
        for (const int8_t bar : analysed(square, shifted))
            CHECK(bar <= 4);
    }
    const auto lowest = [](int) { return -32768.0; };
    for (const int8_t bar : analysed(lowest, lowest))
        CHECK(bar <= 6);
    uint32_t random = 1;
    const auto noise = [&](int) { random = random * 1664525 + 1013904223; return random >> 31 ? 32767.0 : -32768.0; };
    for (int run = 0; run < 20; run++)
        for (const int8_t bar : analysed(noise, noise))
            CHECK(bar <= 4);
}

static void test_quiet_next_to_loud()
{
    const auto loud = sine(100, 0), quiet = sine(8600, -50);
    const auto mix = [&](int i) { return loud(i) * 0.9 + quiet(i); };
    CHECK_NEAR(analysed(mix, mix)[17], -50, 1.5);
}

static void test_cut_is_added_back()
{
    const bars plain = analysed(sine(1150, -30), silence), raised = analysed(sine(1150, -30), silence, 44100, 12);
    const size_t bar = highest(plain);
    CHECK(highest(raised) == bar && raised[bar] == plain[bar] + 12);
    CHECK(analysed(sine(1150, 0), sine(1150, 0), 44100, 24)[bar] == 24); // Above full scale it doesn't wrap
    for (const int8_t quiet : analysed(silence, silence, 44100, 24))
        CHECK(quiet == FLOOR_DB);
}

int main()
{
    test_edges_match_the_sliders();
    test_silence();
    test_tones();
    test_channels();
    test_loudest_sound();
    test_quiet_next_to_loud();
    test_cut_is_added_back();

    std::printf("spectrum: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
