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
static audio run(dsp::processor& p, audio a)
{
    for (size_t frame = 0; frame < a.size() / 2; frame += 256)
        p.process(&a[2 * frame], std::min<size_t>(256, a.size() / 2 - frame));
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
        p.voice_db = (float)(run % 3 == 0 ? pick(0, 12) : 0);
        if (p.voice_db > 0)
            bands.push_back({ t::peak, 2000, p.voice_db, (float)(0.8 * std::pow(10, -p.voice_db / 40)) }); // The same as the voice boost's response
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

static dsp::preset voice(float voice_db, dsp::leveller_settings l = NO_LEVELLER)
{
    dsp::preset p = eq({ }, 0, l);
    p.voice_db = voice_db;
    return p;
}

static void add_to(audio& a, const audio& b, double gain)
{
    for (size_t i = 0; i < a.size() && i < b.size(); i++)
        a[i] = (int16_t)std::clamp<double>(a[i] + b[i] * gain, -32768, 32767);
}

static void test_voice_boost()
{
    dsp::processor off;
    off.set_preset(voice(0));
    CHECK(off.is_bypassed());

    // In the middle: raised by the full amount around 2 kHz, less further away, not at all in the bass
    for (const float db : { 3.0f, 6.0f, 12.0f })
        for (const double f : { 60.0, 500.0, 1000.0, 2000.0, 4000.0, 12000.0 })
        {
            dsp::processor p;
            p.set_preset(voice(db));
            CHECK(!p.is_bypassed());
            const audio out = run(p, sine(f, amplitude(-20), 1));
            const std::complex<double> s(0, std::tan(PI * f / RATE) / std::tan(PI * 2000 / RATE));
            const double expected = 20 * std::log10(std::abs(1.0 + (std::pow(10.0, db / 20) - 1) * (s / 0.8) / (s * s + s / 0.8 + 1.0)));
            CHECK_NEAR(level_at(out, f, 0.5, 1), -20 + expected, 0.1);
            CHECK_NEAR(level_at(out, f, 0.5, 1, 1), -20 + expected, 0.1);
        }

    // Opposite, on one side only, or independent in the channels: unchanged
    for (const double right : { -1.0, 0.0 })
    {
        dsp::processor p;
        p.set_preset(voice(12));
        const audio in = sine(2000, amplitude(-20), 1, right);
        const audio out = run(p, in);
        CHECK_NEAR(level_at(out, 2000, 0.5, 1), -20, 0.05);
        int difference = 0;
        for (size_t i = 0; i < in.size(); i++)
            difference = std::max(difference, std::abs(in[i] - out[i]));
        CHECK(difference <= 1);
    }
    {
        dsp::processor p;
        p.set_preset(voice(12));
        const audio in = noise(3000, 4), out = run(p, in);
        double before = 0, after = 0;
        for (size_t i = 0; i < in.size(); i++)
        {
            before += (double)in[i] * in[i];
            after += (double)out[i] * out[i];
        }
        CHECK_NEAR(10 * std::log10(after / before), 0, 0.5);
    }

    // A voice over quieter, independent noise is raised almost fully; when it stops, the noise goes back
    {
        dsp::processor p;
        p.set_preset(voice(6));
        audio in = sine(2000, amplitude(-20), 2);
        append(in, sine(2000, 0, 3));
        add_to(in, noise(3000, 5), 1);
        const audio out = run(p, in);
        CHECK_NEAR(level_at(out, 2000, 1, 2), -14, 0.7);
        double before = 0, after = 0;
        for (size_t i = 4 * RATE * 2; i < in.size(); i++)
        {
            before += (double)in[i] * in[i];
            after += (double)out[i] * out[i];
        }
        CHECK_NEAR(10 * std::log10(after / before), 0, 0.5);
    }

    // Quiet speech too, and nothing out of nothing
    {
        dsp::processor p;
        p.set_preset(voice(6));
        CHECK_NEAR(level_at(run(p, sine(2000, amplitude(-50), 1)), 2000, 0.5, 1), -44, 0.5);
        const audio out = run(p, sine(1000, 0, 2));
        CHECK(peak(out, 1) == 0);
    }

    // Loud: the limiter holds it, also with everything else at its maximum
    for (const double f : { 1000.0, 2000.0, 3000.0 })
    {
        dsp::processor p;
        dsp::preset all = eq({ { dsp::band_type::peak, 2000, 12, 0.7f }, { dsp::band_type::peak, 3000, 12, 0.7f } }, 12, LEVELLER);
        all.voice_db = 12;
        p.set_preset(all);
        const audio out = run(p, sine(f, 32767, 0.5));
        CHECK(peak(out) <= 32767 && peak(out, 0.2) <= amplitude(-0.8));
        CHECK(level_at(out, f, 0.2, 0.5) > -12);
    }

    // Switching it on while playing doesn't click: no step larger than the boosted sine's own
    {
        dsp::processor p;
        p.set_preset(eq({ }, 0, LEVELLER));
        audio out = run(p, sine(200, amplitude(-20), 1.0));
        p.set_preset(voice(12, LEVELLER));
        const audio more = run(p, sine(200, amplitude(-20), 1.0));
        int step = 0;
        for (size_t i = 2; i < more.size(); i += 2)
            step = std::max(step, std::abs(more[i] - more[i - 2]));
        CHECK(step < 2 * 2 * PI * 200 / RATE * amplitude(-20 + 10));
    }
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

int main()
{
    test_bypass_is_bit_exact();
    test_eq_response();
    test_eq_is_clean();
    test_silence_after_sound_is_silent();
    test_overload_does_not_wrap();
    test_all_bands_together();
    test_highest_gain();
    test_limiter();
    test_voice_boost();
    test_leveller_curve();
    test_leveller_keeps_stereo_balance();
    test_leveller_timing();
    test_gain_changes_are_smooth();

    std::printf("dsp: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
