// Host unit tests for the equalizer, leveller and limiter (audio/dsp.cpp). Run with tests/run_tests.sh.

#include "audio/dsp.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <vector>

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond) check((cond), #cond, __FILE__, __LINE__)
#define CHECK_NEAR(value, expected, tolerance) check_near((value), (expected), (tolerance), #value, __FILE__, __LINE__)

static void check(bool ok, const char* what, const char* file, int line)
{
    ++g_checks;
    if (!ok)
    {
        ++g_failures;
        std::printf("FAIL %s:%d: %s\n", file, line, what);
    }
}

static void check_near(double value, double expected, double tolerance, const char* what, const char* file, int line)
{
    ++g_checks;
    if (!(std::fabs(value - expected) <= tolerance))
    {
        ++g_failures;
        std::printf("FAIL %s:%d: %s is %.3f, expected %.3f +- %.3f\n", file, line, what, value, expected, tolerance);
    }
}

static constexpr double PI = 3.14159265358979323846;
static constexpr int RATE = 44100;
using audio = std::vector<int16_t>; // Interleaved left, right

static constexpr dsp::leveller_settings NO_LEVELLER = { };
static constexpr dsp::leveller_settings LEVELLER = { true, -35, 3, 10, -65, 5, 300 };

static double amplitude(double db)
{
    return 32768 * std::pow(10.0, db / 20);
}

static audio sine(double frequency, double peak, double seconds, double right_scale = 1, int rate = RATE)
{
    audio a;
    const int n = (int)(seconds * rate);
    for (int i = 0; i < n; i++)
    {
        const double s = peak * std::sin(2 * PI * frequency * i / rate);
        a.push_back((int16_t)std::lround(std::clamp(s, -32768.0, 32767.0)));
        a.push_back((int16_t)std::lround(std::clamp(s * right_scale, -32768.0, 32767.0)));
    }
    return a;
}

static void append(audio& a, const audio& b)
{
    a.insert(a.end(), b.begin(), b.end());
}

/// Process in the firmware's buffer size
static std::vector<int32_t> run(dsp::processor& p, std::vector<int32_t> a)
{
    for (size_t frame = 0; frame < a.size() / 2; frame += 256)
        p.process(&a[2 * frame], std::min<size_t>(256, a.size() / 2 - frame));
    return a;
}

static audio run(dsp::processor& p, audio a)
{
    std::vector<int32_t> samples(a.size());
    dsp::from_16_bit(a.data(), samples.data(), a.size());
    samples = run(p, samples);
    std::transform(samples.begin(), samples.end(), a.begin(), dsp::to_16_bit);
    return a;
}

/// Amplitude of one frequency in dBFS, by correlation over [from, to) seconds
static double level_at(const audio& a, double frequency, double from, double to, int channel = 0, int rate = RATE)
{
    const int first = (int)(from * rate);
    const int count = (int)(std::floor((to - from) * frequency) / frequency * rate); // Whole periods
    std::complex<double> sum = 0;
    for (int i = first; i < first + count; i++)
        sum += (double)a[2 * i + channel] * std::polar(1.0, -2 * PI * frequency * i / rate);
    return 20 * std::log10(std::abs(sum) * 2 / count / 32768);
}

static int peak(const audio& a, double from = 0, double to = 1e9)
{
    int result = 0;
    for (size_t i = (size_t)(from * RATE) * 2; i < a.size() && i < (size_t)(to * RATE) * 2; i++)
        result = std::max(result, std::abs((int)a[i]));
    return result;
}

static audio noise(int peak_value, double seconds)
{
    audio a;
    uint32_t state = 12345;
    for (int i = 0; i < (int)(seconds * RATE) * 2; i++)
    {
        state = state * 1664525u + 1013904223u;
        a.push_back((int16_t)((int)(state >> 16) % (2 * peak_value + 1) - peak_value));
    }
    return a;
}

/// The bands' theoretical response, from floating-point cookbook formulas written independently of dsp.cpp: the
/// analog prototype through the bilinear transform
static double expected_db(const std::vector<dsp::band>& bands, double frequency, int rate = RATE)
{
    std::complex<double> h = 1;
    for (const dsp::band& b : bands)
    {
        const std::complex<double> s(0, std::tan(PI * frequency / rate) / std::tan(PI * b.frequency_hz / rate));
        const double a = std::pow(10.0, b.gain_db / 40), q = b.q, r = std::sqrt(a);
        switch (b.type)
        {
            case dsp::band_type::peak:       h *= (s * s + s * (a / q) + 1.0) / (s * s + s / (a * q) + 1.0); break;
            case dsp::band_type::low_shelf:  h *= a * (s * s + s * (r / q) + a) / (a * s * s + s * (r / q) + 1.0); break;
            case dsp::band_type::high_shelf: h *= a * (a * s * s + s * (r / q) + 1.0) / (s * s + s * (r / q) + a); break;
            case dsp::band_type::high_pass:  h *= s * s / (s * s + s / q + 1.0); break;
        }
    }
    return 20 * std::log10(std::abs(h));
}

static dsp::preset eq(const std::vector<dsp::band>& bands, float preamp_db = 0, dsp::leveller_settings l = NO_LEVELLER)
{
    dsp::preset p = { "test", preamp_db, bands.size(), { }, l };
    std::copy(bands.begin(), bands.end(), p.bands);
    return p;
}

static void test_bypass_is_bit_exact()
{
    const audio in = noise(32767, 0.1);
    dsp::processor p;
    CHECK(p.is_bypassed());
    CHECK(run(p, in) == in);
    p.set_preset(eq({ }));
    CHECK(p.is_bypassed());
    CHECK(run(p, in) == in);
    p.set_preset(eq({ { dsp::band_type::peak, 1000, 3, 1 } }));
    CHECK(!p.is_bypassed());
    p.set_preset(eq({ }));
    CHECK(run(p, in) == in);
}

static void test_eq_response()
{
    using t = dsp::band_type;
    const std::vector<std::vector<dsp::band>> cases = {
        { { t::low_shelf, 200, -5, 0.7f }, { t::peak, 400, -2, 1 }, { t::peak, 3000, 4, 0.8f } }, // Dialogue's filters
        { { t::peak, 30, 6, 2 } },                                                                // Room bass
        { { t::low_shelf, 60, 12, 0.7f } },
        { { t::high_shelf, 6000, -12, 0.7f } },
        { { t::high_shelf, 200, 12, 0.7f } },                                                     // Largest coefficients
        { { t::high_pass, 80, 0, 0.7f } },
        { { t::low_shelf, 100, 12, 0.7f }, { t::peak, 250, -12, 0.8f }, { t::peak, 1000, 12, 0.8f }, { t::peak, 3000, -12, 0.8f }, { t::high_shelf, 7000, 12, 0.7f } },
        { { t::peak, 20, 12, 1 } }, { { t::peak, 1000, 12, 0.3f } }, { { t::peak, 12000, 6, 1 } }, { { t::low_shelf, 100, 6, 2 } },
        { { t::peak, 50, 6, 4 }, { t::peak, 120, -9, 5 }, { t::peak, 1000, 3, 1 }, { t::peak, 5000, -4, 2 }, { t::high_shelf, 10000, 3, 0.7f } },
    };
    for (const int rate : { 44100, 48000 })
    {
        for (const auto& bands : cases)
        {
            for (const double f : { 25.0, 50.0, 100.0, 200.0, 400.0, 1000.0, 3000.0, 8000.0, 15000.0 })
            {
                dsp::processor p;
                p.set_preset(eq(bands));
                p.set_sample_rate(rate);
                const audio out = run(p, sine(f, amplitude(-20), 1.0, 1, rate));
                CHECK_NEAR(level_at(out, f, 0.5, 1.0, 0, rate), -20 + expected_db(bands, f, rate), 0.05);
                CHECK_NEAR(level_at(out, f, 0.5, 1.0, 1, rate), -20 + expected_db(bands, f, rate), 0.05);
            }
        }
    }
}

static void test_eq_is_clean()
{
    // A low, narrow band is where fixed-point filters get noisy. Compare with the ideal output of a sine
    const std::vector<dsp::band> bands = { { dsp::band_type::peak, 30, 6, 2 }, { dsp::band_type::low_shelf, 60, 6, 0.7f } };
    dsp::processor p;
    p.set_preset(eq(bands));
    const audio out = run(p, sine(1000, amplitude(-20), 2.0));
    const double a = 32768 * std::pow(10.0, level_at(out, 1000, 1.0, 2.0) / 20);
    std::complex<double> phase = 0;
    for (int i = RATE; i < 2 * RATE; i++)
        phase += (double)out[2 * i] * std::polar(1.0, -2 * PI * 1000 * i / RATE);
    double error = 0;
    for (int i = RATE; i < 2 * RATE; i++)
        error += std::pow(out[2 * i] - a * std::cos(2 * PI * 1000 * i / RATE + std::arg(phase)), 2);
    const double noise_db = 10 * std::log10(error / RATE) - 20 * std::log10(32768);
    CHECK(noise_db < -94); // 16-bit rounding of the input and the output alone gives -98
}

static void test_silence_after_sound_is_silent()
{
    dsp::processor p;
    p.set_preset(eq({ { dsp::band_type::peak, 30, 12, 5 }, { dsp::band_type::low_shelf, 200, -5, 0.7f } }, 0, LEVELLER));
    audio in = noise(20000, 0.5);
    append(in, audio(RATE * 2 * 3, 0));
    const audio out = run(p, in);
    CHECK(peak(out, 3.0) == 0); // No hum or hiss left circulating in the filters
}

static void test_overload_does_not_wrap()
{
    // Full-scale square wave into +12 dB everywhere: must clip or limit, never wrap to the other sign
    dsp::processor p;
    p.set_preset(eq({ { dsp::band_type::peak, 100, 12, 0.5f }, { dsp::band_type::low_shelf, 500, 12, 0.7f },
                      { dsp::band_type::peak, 100, 12, 0.5f } }, 12, LEVELLER));
    audio in;
    for (int i = 0; i < RATE; i++)
        in.insert(in.end(), 2, (i / 220) % 2 == 0 ? 32767 : -32768); // About 100 Hz
    const audio out = run(p, in);
    int wrong_sign = 0;
    for (int i = RATE / 2; i < RATE; i++)
        if (i % 220 > 60 && (out[2 * i] > 0) != (in[2 * i] > 0))
            wrong_sign++;
    CHECK(wrong_sign == 0);

    // Every kind of band, driven far over full scale at its own frequency: the output keeps the sign of the ideal one
    using t = dsp::band_type;
    for (const dsp::band& b : { dsp::band{ t::peak, 100, 12, 1.5f }, { t::peak, 1000, 12, 10 }, { t::peak, 1000, -12, 3 }, { t::low_shelf, 200, 12, 1 },
                                { t::high_shelf, 2000, 12, 1 }, { t::peak, 60, 12, 0.8f }, { t::high_shelf, 7000, 12, 0.7f } })
    {
        dsp::processor q;
        q.set_preset(eq({ b }, 12));
        const float f = b.type == t::low_shelf ? 50 : b.type == t::high_shelf ? 10000 : b.frequency_hz;
        const audio tone = run(q, sine(f, 32767, 1.0));
        CHECK(level_at(tone, f, 0.5, 1.0) > -1.5);  // Clipped or limited to about full scale, in phase with itself...
        CHECK(peak(tone) <= amplitude(-0.9));
        int jumps = 0;                              // ...and without wrapping: no steps a tone this low can't make
        const double largest = amplitude(0) * 2.5 * std::min(1.0, 2 * PI * f / RATE * 4);
        for (size_t i = RATE / 10 * 2; i < tone.size(); i += 2) // Once the limiter has settled
            jumps += std::abs(tone[i] - tone[i - 2]) > largest;
        CHECK(jumps == 0);
    }
    CHECK(peak(out) <= amplitude(-0.9));
}

static void test_all_bands_together()
{
    // Five sliders and four filters, as many as there can be
    using t = dsp::band_type;
    const std::vector<dsp::band> bands = { { t::peak, 120, -6, 4 }, { t::peak, 700, 5, 2 }, { t::high_pass, 30, 0, 0.7f }, { t::peak, 5000, -4, 8 },
        { t::low_shelf, 110, 4, 0.7f }, { t::peak, 250, -3, 0.7f }, { t::peak, 1000, 3, 0.7f }, { t::peak, 3000, 5, 0.7f }, { t::high_shelf, 7000, -5, 0.7f } };
    CHECK(bands.size() == dsp::MAX_BANDS);
    for (const double f : { 40.0, 120.0, 250.0, 700.0, 1000.0, 3000.0, 5000.0, 12000.0 })
    {
        dsp::processor p;
        p.set_preset(eq(bands, -10));
        CHECK_NEAR(level_at(run(p, sine(f, amplitude(-10), 1.5)), f, 1.0, 1.5), expected_db(bands, f) - 20, 0.15);
    }

    std::vector<dsp::band> loud = bands; // Everything raised as far as it goes, with the level lowered as far as it goes
    for (dsp::band& b : loud)
        b.gain_db = 12;
    for (const float preamp_db : { -24.0f, 0.0f })
    {
        dsp::processor p;
        p.set_preset(eq(loud, preamp_db));
        const audio out = run(p, noise(32767, 2.0));
        CHECK(peak(out) <= amplitude(-0.9));
        const audio tone = run(p, sine(700, 32767, 1.0));
        CHECK(level_at(tone, 700, 0.5, 1.0) > -2);
    }
}

static void test_highest_gain()
{
    using t = dsp::band_type;
    CHECK(dsp::highest_gain_db(eq({ })) == 0);
    CHECK_NEAR(dsp::highest_gain_db(eq({ { t::peak, 700, -6, 1 }, { t::high_pass, 80, 0, 0.7f } })), 0, 0.05);
    CHECK_NEAR(dsp::highest_gain_db(eq({ { t::high_pass, 80, 0, 4 } })), 12.04, 0.05); // Its resonance

    // Against the highest point of the theoretical response, for many combinations
    uint32_t random = 7;
    const auto pick = [&](int low, int high) { random = random * 1664525u + 1013904223u; return low + (int)((random >> 16) % (uint32_t)(high - low + 1)); };
    double largest_miss = 0;
    for (int run = 0; run < 300; run++)
    {
        std::vector<dsp::band> bands = { { t::low_shelf, 110, 0, 0.7f }, { t::peak, 250, 0, 0.7f }, { t::peak, 1000, 0, 0.7f }, { t::peak, 3000, 0, 0.7f }, { t::high_shelf, 7000, 0, 0.7f } };
        for (int i = pick(0, 4); i > 0; i--)
            bands.push_back({ (t)pick(0, 3), (float)(20 * std::pow(1000, pick(0, 1000) / 1000.0)), 0, pick(30, 400) / 100.0f });
        for (dsp::band& b : bands)
            b.gain_db = (float)pick(-24, 24) / 2;
        dsp::preset p = eq(bands);
        double highest = 0;
        for (int i = 0; i <= 700; i++)
            highest = std::max(highest, expected_db(bands, 20 * std::pow(1000, i / 700.0)));
        const double found = dsp::highest_gain_db(p);
        CHECK(found <= highest + 0.2);
        largest_miss = std::max(largest_miss, highest - found);
    }
    std::printf("dsp: highest gain found to within %.1f dB\n", largest_miss);
    CHECK(largest_miss < 1.5); // The limiter takes care of the rest
}

static void test_limiter()
{
    // Quiet, so that the boost is fully on, then suddenly full scale
    dsp::processor p;
    p.set_preset(eq({ { dsp::band_type::peak, 3000, 4, 0.8f } }, 0, LEVELLER));
    audio in = sine(500, amplitude(-40), 2.0);
    append(in, sine(3000, 32767, 0.5));
    append(in, noise(32767, 0.5));
    const audio out = run(p, in);
    CHECK(peak(out) <= amplitude(-0.9));

    // With everything at its maximum
    for (const double f : { 1000.0, 2000.0, 3000.0 })
    {
        dsp::processor all;
        all.set_preset(eq({ { dsp::band_type::peak, 2000, 12, 0.7f }, { dsp::band_type::peak, 3000, 12, 0.7f } }, 12, LEVELLER));
        const audio loud = run(all, sine(f, 32767, 0.5));
        CHECK(peak(loud, 0.2) <= amplitude(-0.8));
        CHECK(level_at(loud, f, 0.2, 0.5) > -12);
    }

    // Without the leveller, below the ceiling, the limiter does nothing
    dsp::processor eq_only;
    eq_only.set_preset(eq({ { dsp::band_type::peak, 3000, 4, 0.8f } }, -4));
    CHECK_NEAR(level_at(run(eq_only, sine(3000, amplitude(-3), 1.0)), 3000, 0.5, 1.0), -3, 0.05);
}

/// Output level (peak, dBFS) of a steady 500 Hz sine through the leveller. A sine's RMS level is 3 dB below its peak
static double levelled(double peak_db, double right_scale = 1, int channel = 0)
{
    dsp::processor p;
    p.set_preset(eq({ }, 0, LEVELLER));
    const audio out = run(p, sine(500, amplitude(peak_db), 4.0, right_scale));
    return level_at(out, 500, 3.0, 4.0, channel);
}

static void test_leveller_curve()
{
    CHECK_NEAR(levelled(-45), -35, 0.3);                       // Quiet speech: the full boost
    CHECK_NEAR(levelled(-34), -24, 0.4);                       // RMS -37, just below the threshold
    CHECK_NEAR(levelled(-17), -17 + 10 - 15 * 2.0 / 3, 0.4);   // RMS -20, 15 dB above it
    CHECK_NEAR(levelled(-5), -5 + 10 - 27 * 2.0 / 3, 0.4);     // Loud: turned down
    CHECK_NEAR(levelled(-70), -70, 1.0);                       // Below the gate: noise isn't raised
    double last = -100;
    for (double db = -80; db <= 0; db += 1) // Louder in is never quieter out
    {
        const double out = levelled(db);
        CHECK(out > last - 0.1);
        last = out;
    }
}

static void test_leveller_keeps_stereo_balance()
{
    for (const double db : { -45.0, -20.0, -3.0 })
        CHECK_NEAR(levelled(db, 0.25, 0) - levelled(db, 0.25, 1), 12.04, 0.1);
}

static void test_leveller_timing()
{
    dsp::processor p;
    p.set_preset(eq({ }, 0, LEVELLER));
    run(p, sine(500, amplitude(-40), 3.0));
    CHECK_NEAR(p.gain_db(), 10, 0.2);
    run(p, sine(500, amplitude(-6), 0.05)); // An explosion is turned down within 50 ms
    CHECK(p.gain_db() < -4);
    const float loud = p.gain_db();
    run(p, sine(500, amplitude(-40), 0.1)); // Coming back up is gradual...
    CHECK(p.gain_db() < loud + 6);
    run(p, sine(500, amplitude(-40), 1.5)); // ...but done after five release times
    CHECK(p.gain_db() > 9);
    run(p, audio(RATE / 5 * 2, 0)); // A 0.2 s pause between words hardly changes it
    CHECK(p.gain_db() > 4);
}

static void test_gain_changes_are_smooth()
{
    // A low tone whose level jumps: consecutive samples must not step by much more than the tone itself does
    dsp::processor p;
    p.set_preset(eq({ }, 0, LEVELLER));
    audio in = sine(100, amplitude(-40), 2.0);
    append(in, sine(100, amplitude(-20), 1.0));
    append(in, sine(100, amplitude(-40), 2.0));
    const audio out = run(p, in);
    int largest = 0;
    for (size_t i = 2; i < out.size(); i += 2)
        largest = std::max(largest, std::abs(out[i] - out[i - 2]));
    const double tone_step = amplitude(-20 + 10) * 2 * PI * 100 / RATE; // At the full boost
    CHECK(largest <= tone_step * 1.2 + 2);
}

static void test_formats()
{
    const int16_t in[] = { 0, 1, -1, 12345, -12345, 32767, -32768 };
    int32_t samples[7];
    dsp::from_16_bit(in, samples, 7);
    CHECK(samples[1] == 2048 && samples[6] == -(1 << dsp::FULL_SCALE_LOG2));
    for (int i = 0; i < 7; i++)
        CHECK(dsp::to_16_bit(samples[i]) == in[i]);
    dsp::to_32_bit(samples, 7, 32768);
    for (int i = 0; i < 7; i++) // Exact at full volume
        CHECK(samples[i] == in[i] * 65536);

    const uint8_t bytes[] = { 0, 0, 0, 1, 0, 0, 0xff, 0xff, 0xff, 0x56, 0x34, 0x12, 0xff, 0xff, 0x7f, 0, 0, 0x80 };
    const int32_t values[] = { 0, 1, -1, 0x123456, 0x7fffff, -0x800000 };
    dsp::from_24_bit(bytes, samples, 6);
    for (int i = 0; i < 6; i++)
        CHECK(samples[i] == values[i] * 8);
    dsp::to_32_bit(samples, 6, 32768);
    for (int i = 0; i < 6; i++)
        CHECK(samples[i] == values[i] * 256);

    // Above full scale it is cut off, and doesn't wrap. At volume 0 it is silent
    int32_t loud[] = { 1 << 26, (1 << 28) - 4096, INT32_MAX, -(1 << 26) - 1, INT32_MIN };
    CHECK(dsp::to_16_bit(loud[0]) == 32767 && dsp::to_16_bit(loud[1]) == 32767 && dsp::to_16_bit(loud[3]) == -32768 && dsp::to_16_bit(loud[4]) == -32768);
    dsp::to_32_bit(loud, 5, 32768);
    CHECK(loud[0] > INT32_MAX - 100 && loud[1] == loud[0] && loud[2] == loud[0] && loud[3] == INT32_MIN && loud[4] == INT32_MIN);
    dsp::to_32_bit(loud, 5, 0);
    CHECK(std::all_of(std::begin(loud), std::end(loud), [](int32_t s) { return s == 0; }));
}

// What is left besides the tone, in dB below full scale, after the sound processing and the volume
static double noise_floor_db(const dsp::preset* preset, int32_t gain_q15)
{
    constexpr double FREQUENCY = 441; // 100 samples
    const double in_peak = (1 << 26) * std::pow(10.0, -40 / 20.0);
    std::vector<int32_t> a;
    for (int i = 0; i < RATE; i++)
        a.insert(a.end(), 2, (int32_t)std::lround(in_peak / 8 * std::sin(2 * PI * FREQUENCY * i / RATE)) * 8); // 24 bit
    dsp::processor p;
    if (preset != nullptr)
        p.set_preset(*preset);
    a = run(p, a);
    dsp::to_32_bit(a.data(), a.size(), gain_q15);

    const int first = RATE / 2, count = 22000; // Whole periods
    std::complex<double> tone = 0;
    double mean = 0, energy = 0;
    for (int i = first; i < first + count; i++)
    {
        tone += (double)a[2 * i] * std::polar(1.0, -2 * PI * FREQUENCY * i / RATE) * 2.0 / (double)count;
        mean += a[2 * i] / (double)count;
    }
    for (int i = first; i < first + count; i++)
        energy += std::pow(a[2 * i] - mean - std::real(tone * std::polar(1.0, 2 * PI * FREQUENCY * i / RATE)), 2);
    CHECK_NEAR(20 * std::log10(std::abs(tone) / 2147483648.0), -40 + 20 * std::log10(gain_q15 / 32768.0) + (preset != nullptr ? 6 : 0), 0.1);
    return 10 * std::log10(energy / count / (2147483648.0 * 2147483648.0 / 2));
}

static void test_quiet_sound_keeps_its_detail()
{
    // 16 bits alone would leave -98 dB
    const dsp::preset peak = eq({ { dsp::band_type::peak, 441, 6, 1 } });
    for (const int32_t gain : { 32768, 8192, 2048, 328 }) // Down to -40 dB
    {
        const double untouched = noise_floor_db(nullptr, gain), equalized = noise_floor_db(&peak, gain);
        std::printf("dsp: noise at %.0f dB volume: %.0f dB, with equalizer %.0f dB\n", 20 * std::log10(gain / 32768.0), untouched, equalized);
        CHECK(untouched < -140);
        CHECK(equalized < -120);
    }
}

/// The response of the width for the difference between the channels, in floating point
static double expected_width(double frequency, double width, int rate)
{
    const std::complex<double> z = std::polar(1.0, -2 * PI * frequency / rate);
    const auto low_pass = [&](double f) { const double k = 1 - std::exp(-2 * PI * f / rate); return k / (1.0 - (1 - k) * z); };
    const std::complex<double> h = 0.5 * width * std::pow(z, std::round(rate * 0.00019)) * low_pass(3000) * (1.0 - low_pass(300));
    return 20 * std::log10(std::abs((1.0 + h) / (1.0 - h)));
}

static void test_width()
{
    dsp::preset wide = eq({ });
    for (const int rate : { 44100, 48000 })
        for (const float width : { 0.3f, 1.0f })
        {
            wide.width = width;
            for (const double frequency : { 50, 100, 300, 500, 1000, 2000, 4000, 8000, 15000 })
            {
                dsp::processor p;
                p.set_sample_rate((uint32_t)rate);
                p.set_preset(wide);
                CHECK(!p.is_bypassed());
                // The same in both channels: unchanged. Opposite: as calculated, and still the same on both sides
                const audio same = run(p, sine(frequency, amplitude(-20), 1, 1, rate)), opposite = run(p, sine(frequency, amplitude(-20), 1, -1, rate));
                CHECK_NEAR(level_at(same, frequency, 0.4, 0.9, 0, rate), -20, 0.02);
                CHECK_NEAR(level_at(opposite, frequency, 0.4, 0.9, 0, rate), -20 + expected_width(frequency, width, rate), 0.1);
                CHECK_NEAR(level_at(opposite, frequency, 0.4, 0.9, 1, rate), level_at(opposite, frequency, 0.4, 0.9, 0, rate), 0.02);
            }
        }

    // A sound on the left only: some of it appears on the right, upside down
    wide.width = 1;
    dsp::processor p;
    p.set_preset(wide);
    const audio left = run(p, sine(500, amplitude(-20), 1, 0));
    CHECK(level_at(left, 500, 0.4, 0.9, 1) > -28 && level_at(left, 500, 0.4, 0.9, 0) > -20);

    // Loud noise and a full-scale square wave in opposite channels: limited, without wrapping around
    audio square;
    for (int i = 0; i < RATE; i++)
    {
        square.push_back(i / 40 % 2 == 0 ? 32767 : -32768);
        square.push_back(i / 40 % 2 == 0 ? -32768 : 32767);
    }
    CHECK(peak(run(p, noise(32767, 1)), 0.1) <= 29300 && peak(run(p, square), 0.1) <= 29300);

    // Moving the slider: no clicks, also while the limiter still holds back the loud sound from before. A step in a slow sine shows in the difference between samples
    const audio tone = sine(400, amplitude(-12), 0.1, -1);
    audio moved;
    for (const float width : { 1.0f, 0.5f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f })
    {
        wide.width = width;
        p.set_preset(wide);
        append(moved, run(p, tone));
    }
    int step = 0;
    for (size_t i = (size_t)(RATE * 0.05) * 2; i + 2 < moved.size(); i += 2)
        step = std::max(step, std::abs(moved[i + 2] - moved[i]));
    CHECK_NEAR(step, amplitude(-12) * std::pow(10.0, expected_width(400, 1, RATE) / 20) * 2 * PI * 400 / RATE, 60);

    // Switched off, it fades out and then leaves everything as it is, also in Flat
    CHECK(p.is_bypassed());
    const audio any = noise(20000, 0.1);
    CHECK(run(p, any) == any);

    // Silence stays silent
    wide.width = 1;
    p.set_preset(wide);
    run(p, noise(20000, 0.2));
    const std::vector<int32_t> quiet = run(p, std::vector<int32_t>(RATE * 2));
    CHECK(std::all_of(quiet.end() - 2000, quiet.end(), [](int32_t s) { return std::abs(s) < 256; })); // -108 dB
}

static void test_raising_a_band_keeps_the_rest()
{
    CHECK(dsp::output_gain_q15(1, 0) == 32768 && dsp::output_gain_q15(0.25f, 0) == 8192 && dsp::output_gain_q15(0, -12) == 0);
    CHECK(dsp::output_gain_q15(1, -12) == 32768 && dsp::output_gain_q15(0.25f, 6) == 8192); // Never above 1, and only back up

    // Bass raised by 12 dB, with room made for it, at -24 dB volume: 2 kHz stays, the bass gets louder, loud bass isn't cut off
    const dsp::preset bass = eq({ { dsp::band_type::low_shelf, 110, 12, 0.7f } }, -12);
    const float volume = std::pow(10.0f, -24 / 20.0f);
    const auto output = [&](const dsp::preset& preset, double frequency, double level) {
        dsp::processor p;
        p.set_preset(preset);
        const audio in = sine(frequency, amplitude(level), 1);
        std::vector<int32_t> samples(in.size());
        dsp::from_16_bit(in.data(), samples.data(), in.size());
        samples = run(p, samples);
        dsp::to_32_bit(samples.data(), samples.size(), dsp::output_gain_q15(volume, preset.preamp_db));
        audio out(samples.size());
        std::transform(samples.begin(), samples.end(), out.begin(), [](int32_t s) { return (int16_t)(s >> 16); });
        return level_at(out, frequency, 0.4, 0.9);
    };
    CHECK_NEAR(output(eq({ }), 2000, -10), -34, 0.1);
    CHECK_NEAR(output(bass, 2000, -10), -34, 0.1);
    CHECK_NEAR(output(bass, 30, -10), -22, 0.3);
    CHECK_NEAR(output(bass, 30, 0), -12, 1.1); // The limiter's 1 dB
}

int main()
{
    test_formats();
    test_quiet_sound_keeps_its_detail();
    test_bypass_is_bit_exact();
    test_eq_response();
    test_eq_is_clean();
    test_silence_after_sound_is_silent();
    test_overload_does_not_wrap();
    test_all_bands_together();
    test_highest_gain();
    test_limiter();
    test_leveller_curve();
    test_leveller_keeps_stereo_balance();
    test_leveller_timing();
    test_gain_changes_are_smooth();
    test_width();
    test_raising_a_band_keeps_the_rest();

    std::printf("dsp: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
