#include "dsp.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>

#if PICO_ON_DEVICE
    #include "pico.h"
    #define DSP_IN_RAM(name) __not_in_flash_func(name) // The per-sample loops: no waiting for the flash cache
#else
    #define DSP_IN_RAM(name) name
#endif

// Number formats
//
// Full scale is at 2^26 (dsp.h): 11 bits below a 16-bit sample's last bit, and 12 dB of headroom above. In the filters
// samples saturate just below 2^28. Biquad coefficients are Q25.
//
// The Cortex-M0+ only multiplies 32 x 32 -> 32 bits, so both factors are split into 16-bit halves. With samples below
// 2^28 the sum of the middle products fits in 32 bits while the coefficients' magnitudes add up to less than 24,
// which bands limited to +-12 dB always satisfy.

namespace dsp
{
    namespace
    {
        constexpr double PI = 3.14159265358979323846;
        constexpr int SHIFT_16_BIT = FULL_SCALE_LOG2 - 15;
        constexpr int32_t SAMPLE_MAX = (1 << 28) - 4096;

        constexpr double DB_PER_OCTAVE = 6.020599913;
        constexpr double MEAN_MS = 10;       // Averaging time of the level measurement
        constexpr double CEILING_DB = -1;    // Limiter
        constexpr double GATE_FADE_DB = 10;

        // The way from a speaker to the ear on the other side, for speakers about 30 degrees to the left and right. The
        // low-pass, which stands for the head, delays by another 0.05 ms
        constexpr double WIDTH_DELAY_S = 0.00019;
        constexpr double WIDTH_LOW_PASS_HZ = 3000;
        constexpr double WIDTH_HIGH_PASS_HZ = 300; // Leaves the bass alone: cancelling it would take a lot of power
        constexpr double MAX_WIDTH = 0.5;          // Of the sound cancelled. More colours the sound too much
        constexpr int32_t WIDTH_STEP = 656;        // Per block: 0 to the most in 36 ms

        constexpr int32_t log2_from_db(double db)
        {
            return (int32_t)(db * 65536 / DB_PER_OCTAVE);
        }

        constexpr int32_t CEILING = log2_from_db(CEILING_DB);
        constexpr int32_t GATE_FADE = log2_from_db(GATE_FADE_DB);
        constexpr int32_t SMALL_GAIN = log2_from_db(0.06);

        // log2(1 + i/32) and 2^(i/32) - 1, Q16
        constexpr uint32_t LOG2_TABLE[33] = {
            0, 2909, 5732, 8473, 11136, 13727, 16248, 18704, 21098, 23433, 25711, 27936, 30109, 32234, 34312, 36346, 38336,
            40286, 42196, 44068, 45904, 47705, 49472, 51207, 52911, 54584, 56229, 57845, 59434, 60997, 62534, 64047, 65536 };
        constexpr uint32_t EXP2_TABLE[33] = {
            0, 1435, 2902, 4400, 5932, 7496, 9096, 10730, 12400, 14106, 15850, 17632, 19454, 21315, 23216, 25160, 27146,
            29175, 31249, 33369, 35534, 37748, 40009, 42320, 44682, 47095, 49562, 52082, 54658, 57289, 59979, 62728, 65536 };

        uint32_t interpolate(const uint32_t (&table)[33], uint32_t fraction_q16)
        {
            const uint32_t index = fraction_q16 >> 11;
            const uint32_t rest = fraction_q16 & 0x7ff;
            return table[index] + (((table[index + 1] - table[index]) * rest) >> 11);
        }

        // log2(value) in Q16. value > 0
        int32_t log2_q16(uint64_t value)
        {
            const int exponent = 63 - __builtin_clzll(value);
            const uint32_t fraction = exponent >= 16 ? (uint32_t)(value >> (exponent - 16)) & 0xffff
                                                     : (uint32_t)(value << (16 - exponent)) & 0xffff;
            return exponent * 65536 + (int32_t)interpolate(LOG2_TABLE, fraction);
        }

        // 2^value in Q23, for value (Q16) up to 4. 0 below -22
        uint32_t exp2_q23(int32_t value)
        {
            const int exponent = value >> 16;
            const uint32_t mantissa = 65536 + interpolate(EXP2_TABLE, (uint32_t)value & 0xffff);
            const int shift = exponent + 7; // Q16 -> Q23
            if (shift >= 0)
                return mantissa << shift;
            return shift < -15 ? 0 : mantissa >> -shift;
        }

        int32_t smoothing_factor(double time_ms, double block_ms)
        {
            return (int32_t)(65536 * (1 - std::exp(-block_ms / std::max(time_ms, 0.01))));
        }

        int32_t scale_q16(int32_t value, int32_t factor)
        {
            return (int32_t)(((int64_t)value * factor) >> 16);
        }
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////
    // Response
    //

    // In single precision and without trigonometry in the inner loop: it runs each time a slider moves
    float highest_gain_db(const preset& p)
    {
        constexpr float RATE = 44100;
        const auto warped = [](float frequency) {
            const float t = std::tan((float)PI * std::min(frequency, RATE * 0.45f) / RATE);
            return t * t;
        };

        const size_t num_bands = std::min(p.num_bands, MAX_BANDS);
        constexpr float FIXED[] = { 20, 60, 250, 1000, 3000, 10000, 20000 };
        std::array<float, std::size(FIXED) + MAX_BANDS> power;
        std::array<float, std::size(FIXED) + MAX_BANDS> points;
        const size_t num_points = std::size(FIXED) + num_bands;
        for (size_t i = 0; i < num_points; i++)
        {
            power[i] = 1;
            if (i < std::size(FIXED))
            {
                points[i] = warped(FIXED[i]);
                continue;
            }
            const band& b = p.bands[i - std::size(FIXED)];
            const float a = std::pow(10.0f, b.gain_db / 40);
            const float peak = warped(b.frequency_hz) * (b.type == band_type::low_shelf ? 1 / a : b.type == band_type::high_shelf ? a : 1); // A sharp shelf has it beside its frequency
            points[i] = std::clamp(peak, points[0], points[std::size(FIXED) - 1]); // Not beyond what can be heard
        }

        for (size_t i = 0; i < num_bands; i++)
        {
            const band& b = p.bands[i];
            const float centre = 1 / warped(b.frequency_hz), a = std::pow(10.0f, b.gain_db / 40), width = 1 / (b.q * b.q);
            for (size_t j = 0; j < num_points; j++)
            {
                // The square of the analog prototype's response; x is the square of the frequency relative to the band's
                const float x = points[j] * centre;
                const auto part = [x](float c0, float c2, float c1_squared) { return (c0 - c2 * x) * (c0 - c2 * x) + c1_squared * x; };
                switch (b.type)
                {
                    case band_type::peak:       power[j] *= part(1, 1, a * a * width) / part(1, 1, width / (a * a)); break;
                    case band_type::low_shelf:  power[j] *= a * a * part(a, 1, a * width) / part(1, a, a * width); break;
                    case band_type::high_shelf: power[j] *= a * a * part(1, a, a * width) / part(a, 1, a * width); break;
                    case band_type::high_pass:  power[j] *= x * x / part(1, 1, width); break;
                }
            }
        }
        return 10 * std::log10(std::max(1.0f, *std::max_element(power.begin(), power.begin() + num_points)));
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////
    // Configuration
    //

    void processor::set_preset(const preset& p)
    {
        preset_ = p;
        preset_.num_bands = std::min(preset_.num_bands, MAX_BANDS);
        configure();
    }

    void processor::set_sample_rate(uint32_t sample_rate)
    {
        if (sample_rate == 0 || sample_rate == sample_rate_)
            return;
        sample_rate_ = sample_rate;
        configure();
    }

    void processor::configure()
    {
        const bool was_bypassed = bypassed_;
        const leveller_settings& l = preset_.leveller;
        flat_ = preset_.num_bands == 0 && preset_.preamp_db == 0 && !l.enabled;
        width_target_ = (int32_t)std::lround(65536 * MAX_WIDTH * std::clamp<double>(preset_.width, 0, 1));
        bypassed_ = flat_ && width_target_ == 0 && width_ == 0;
        if (bypassed_)
            return;

        preamp_ = (int32_t)std::lround((1 << 12) *
                                       std::pow(10.0, std::clamp<double>(preset_.preamp_db, -24, 12) / 20));
        for (size_t i = 0; i < preset_.num_bands; i++)
        {
            const band& b = preset_.bands[i];
            const structure previous = structures_[i];
            if (design_svf(b, sample_rate_, &svf_coefficients_[i]))
            {
                structures_[i] = b.type == band_type::peak ? structure::peak : structure::shelf;
            }
            else
            {
                structures_[i] = structure::biquad;
                coefficients_[i] = design(b, sample_rate_);
            }
            if ((previous == structure::biquad) != (structures_[i] == structure::biquad))
            {
                states_[0][i] = states_[1][i] = { };
                svf_states_[0][i] = svf_states_[1][i] = { };
            }
        }

        const auto one_pole = [this](double frequency) { return (int32_t)std::lround(32768 * (1 - std::exp(-2 * PI * frequency / sample_rate_))); };
        width_low_pass_ = one_pole(WIDTH_LOW_PASS_HZ);
        width_high_pass_ = one_pole(WIDTH_HIGH_PASS_HZ);
        width_delay_ = std::clamp<size_t>((size_t)std::lround(sample_rate_ * WIDTH_DELAY_S), 1, WIDTH_BUFFER - 1);

        const double block_ms = 1000.0 * BLOCK_FRAMES / sample_rate_;
        threshold_ = log2_from_db(l.threshold_db);
        gate_ = log2_from_db(l.gate_db);
        boost_ = l.enabled ? log2_from_db(std::clamp<double>(l.boost_db, 0, 18)) : 0;
        slope_ = l.enabled ? (int32_t)(65536 * (1 - 1 / std::max<double>(l.ratio, 1))) : 0;
        mean_factor_ = smoothing_factor(MEAN_MS, block_ms);
        // Without the leveller, the limiter still needs a release time
        attack_factor_ = smoothing_factor(l.enabled ? l.attack_ms : 5, block_ms);
        release_factor_ = smoothing_factor(l.enabled ? l.release_ms : 200, block_ms);

        // Bands that weren't running still hold old audio
        for (size_t i = was_bypassed ? 0 : configured_bands_; i < preset_.num_bands; i++)
        {
            states_[0][i] = states_[1][i] = { };
            svf_states_[0][i] = svf_states_[1][i] = { };
        }
        configured_bands_ = preset_.num_bands;
        if (was_bypassed)
        {
            mean_square_ = 0;
            gain_log2_ = 0;
            gain_ = 1u << 23;
        }
    }

    // The trapezoidal state-variable filter from Andrew Simper's "Solving the continuous SVF equations using
    // trapezoidal integration and equivalent currents". Returns false for bands it isn't used for: its internal signals
    // can be Q times (peak: Q times the square root of the boost) larger than the input, which must fit in 32 bits.
    bool processor::design_svf(const band& b, double sample_rate, svf_coefficients* result)
    {
        const double frequency = std::clamp<double>(b.frequency_hz, 10, sample_rate * 0.45);
        const double q = std::clamp<double>(b.q, 0.1, 10);
        const double a = std::pow(10.0, std::clamp<double>(b.gain_db, -12, 12) / 40);
        double g = std::tan(PI * frequency / sample_rate);
        double k = 1 / q;
        double mix_input = 1, mix_band = 0, mix_low = 0;
        double resonance = q;
        double max_resonance = 1;
        switch (b.type)
        {
            case band_type::peak:
                k = 1 / (q * a);
                mix_band = k * (a * a - 1);
                resonance = q * a;
                max_resonance = 3;
                break;
            case band_type::low_shelf:
                g /= std::sqrt(a);
                mix_band = k * (a - 1);
                mix_low = a * a - 1;
                break;
            case band_type::high_shelf:
                g *= std::sqrt(a);
                mix_input = a * a;
                mix_band = k * (1 - a) * a;
                mix_low = 1 - a * a;
                break;
            case band_type::high_pass:
                mix_band = -k;
                mix_low = -1;
                break;
        }
        if (g >= 1 || resonance > max_resonance || std::fabs(mix_band) >= 7.9)
            return false;

        const double divisor = 1 + g * (g + k);
        const auto normalize = [](double value, int32_t* mantissa, int32_t* shift) // 0 < value < 1
        {
            int exponent;
            const double m = std::frexp(value, &exponent); // 0.5 to 1
            *mantissa = std::min<int32_t>((int32_t)std::lround(m * 32768), 32767);
            *shift = -exponent;
        };
        normalize(1 - 1 / divisor, &result->damping, &result->damping_shift);
        normalize(g / divisor, &result->band, &result->band_shift);
        normalize(g, &result->low, &result->low_shift);
        result->mix_input = (int32_t)std::lround(mix_input * 4096);
        result->mix_band = (int32_t)std::lround(mix_band * 4096);
        result->mix_low = (int32_t)std::lround(mix_low * 4096);
        return true;
    }

    // Robert Bristow-Johnson's Audio EQ Cookbook
    processor::coefficients processor::design(const band& b, double sample_rate)
    {
        const double frequency = std::clamp<double>(b.frequency_hz, 10, sample_rate * 0.45);
        const double gain_db = std::clamp<double>(b.gain_db, -12, 12);
        const double q = std::clamp<double>(b.q, 0.1, 10);
        const double w = 2 * PI * frequency / sample_rate;
        const double cosine = std::cos(w);
        const double alpha = std::sin(w) / (2 * q);
        const double a = std::pow(10.0, gain_db / 40);

        double b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;
        switch (b.type)
        {
            case band_type::peak:
                b0 = 1 + alpha * a;
                b1 = -2 * cosine;
                b2 = 1 - alpha * a;
                a0 = 1 + alpha / a;
                a1 = -2 * cosine;
                a2 = 1 - alpha / a;
                break;
            case band_type::low_shelf:
            case band_type::high_shelf:
            {
                // The high shelf is the low shelf mirrored in frequency
                const double c = b.type == band_type::low_shelf ? cosine : -cosine;
                const double sign = b.type == band_type::low_shelf ? 1 : -1;
                const double root = 2 * std::sqrt(a) * alpha;
                b0 = a * ((a + 1) - (a - 1) * c + root);
                b1 = sign * 2 * a * ((a - 1) - (a + 1) * c);
                b2 = a * ((a + 1) - (a - 1) * c - root);
                a0 = (a + 1) + (a - 1) * c + root;
                a1 = sign * -2 * ((a - 1) + (a + 1) * c);
                a2 = (a + 1) + (a - 1) * c - root;
                break;
            }
            case band_type::high_pass:
                b0 = (1 + cosine) / 2;
                b1 = -(1 + cosine);
                b2 = (1 + cosine) / 2;
                a0 = 1 + alpha;
                a1 = -2 * cosine;
                a2 = 1 - alpha;
                break;
        }

        const double values[NUM_COEFFICIENTS] = { b0 / a0, b1 / a0, b2 / a0, -a1 / a0, -a2 / a0 };
        coefficients result;
        for (size_t i = 0; i < NUM_COEFFICIENTS; i++)
        {
            const int32_t fixed = (int32_t)std::lround(values[i] * (1 << 25));
            result.high[i] = fixed >> 16;
            result.low[i] = (uint32_t)fixed & 0xffff;
        }
        return result;
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////
    // Processing
    //

    namespace
    {
        // sample * coefficient / 2^16, for a signed 16-bit coefficient
        inline __attribute__((always_inline)) int32_t multiply(int32_t sample, int32_t coefficient)
        {
            return (sample >> 16) * coefficient + (((int32_t)((uint32_t)sample & 0xffff) * coefficient) >> 16);
        }

        // sample * mantissa / 2^15 / 2^shift
        inline __attribute__((always_inline)) int32_t scale(int32_t sample, int32_t mantissa, int32_t shift)
        {
            return (multiply(sample, mantissa) * 2) >> shift;
        }

        inline __attribute__((always_inline)) int32_t saturate(int32_t sample)
        {
            return sample > SAMPLE_MAX ? SAMPLE_MAX : sample < -SAMPLE_MAX ? -SAMPLE_MAX : sample;
        }
    }

    void DSP_IN_RAM(from_16_bit)(const int16_t* from, int32_t* to, size_t num_samples)
    {
        for (size_t i = 0; i < num_samples; i++)
            to[i] = from[i] * (1 << SHIFT_16_BIT);
    }

    void DSP_IN_RAM(from_24_bit)(const uint8_t* from, int32_t* to, size_t num_samples)
    {
        for (size_t i = 0; i < num_samples; i++, from += 3) // To the top of the word first, for the sign
            to[i] = (int32_t)((uint32_t)from[0] << 8 | (uint32_t)from[1] << 16 | (uint32_t)from[2] << 24) >> (31 - FULL_SCALE_LOG2);
    }

    int16_t DSP_IN_RAM(to_16_bit)(int32_t sample)
    {
        return (int16_t)std::clamp<int32_t>((sample + (1 << (SHIFT_16_BIT - 1))) >> SHIFT_16_BIT, INT16_MIN, INT16_MAX);
    }

    void DSP_IN_RAM(to_32_bit)(int32_t* samples, size_t num_samples, int32_t gain_q15)
    {
        constexpr int32_t FULL_SCALE = 1 << FULL_SCALE_LOG2;
        for (int32_t* const end = samples + num_samples; samples != end; samples++)
        {
            const int32_t s = *samples >= FULL_SCALE ? FULL_SCALE - 1 : *samples < -FULL_SCALE ? -FULL_SCALE : *samples;
            *samples = (s >> 16) * gain_q15 * 64 + (int32_t)((((uint32_t)s & 0xffff) * (uint32_t)gain_q15) >> 10);
        }
    }

    int32_t output_gain_q15(float volume, float preamp_db)
    {
        const float gain = volume * std::pow(10.0f, std::max(-preamp_db, 0.0f) / 20);
        return (int32_t)std::lround(32768 * std::clamp(gain, 0.0f, 1.0f));
    }

    void DSP_IN_RAM(processor::run_peak)(const svf_coefficients& c, svf_state& s, int32_t* samples, size_t count)
    {
        const int32_t damping = c.damping, band = c.band, low = c.low, mix = c.mix_band;
        const int32_t damping_shift = c.damping_shift, band_shift = c.band_shift, low_shift = c.low_shift;
        int32_t s1 = s.s1, s2 = s.s2;
        for (int32_t* const end = samples + count; samples != end; samples++)
        {
            const int32_t x = *samples;
            const int32_t v1 = s1 - scale(s1, damping, damping_shift) + scale(x - s2, band, band_shift);
            const int32_t rise = scale(v1, low, low_shift);
            s1 = 2 * v1 - s1;
            s2 += 2 * rise;
            *samples = saturate(x + multiply(v1, mix) * 16);
        }
        s = { s1, s2 };
    }

    void DSP_IN_RAM(processor::run_shelf)(const svf_coefficients& c, svf_state& s, int32_t* samples, size_t count)
    {
        const int32_t damping = c.damping, band = c.band, low = c.low;
        const int32_t damping_shift = c.damping_shift, band_shift = c.band_shift, low_shift = c.low_shift;
        const int32_t mix_input = c.mix_input, mix_band = c.mix_band, mix_low = c.mix_low;
        int32_t s1 = s.s1, s2 = s.s2;
        for (int32_t* const end = samples + count; samples != end; samples++)
        {
            const int32_t x = *samples;
            const int32_t v1 = s1 - scale(s1, damping, damping_shift) + scale(x - s2, band, band_shift);
            const int32_t rise = scale(v1, low, low_shift);
            const int32_t v2 = s2 + rise;
            s1 = 2 * v1 - s1;
            s2 = v2 + rise;
            const int32_t sum = multiply(x, mix_input) + multiply(v1, mix_band) + multiply(v2, mix_low);
            *samples = sum >= (SAMPLE_MAX >> 4) ? SAMPLE_MAX : sum <= -(SAMPLE_MAX >> 4) ? -SAMPLE_MAX : sum * 16;
        }
        s = { s1, s2 };
    }

    // Direct form 1. sum = high * 2^32 + middle * 2^16 is the output in Q25 (x 2^25)
    void DSP_IN_RAM(processor::run_biquad)(const coefficients& c, biquad_state& s, int32_t* samples, size_t count)
    {
        int32_t x1 = s.x1, x2 = s.x2, y1 = s.y1, y2 = s.y2;
        int32_t error = s.error;

        for (int32_t* const end = samples + count; samples != end; samples++)
        {
            const int32_t x = *samples;
            int32_t high = 0;
            int32_t middle = error;

            const auto add_product = [&](int32_t sample, int index)
            {
                const int32_t sample_high = sample >> 16;
                const uint32_t sample_low = (uint32_t)sample & 0xffff;
                middle += (int32_t)((sample_low * c.low[index]) >> 16);
                middle += sample_high * (int32_t)c.low[index];
                middle += (int32_t)sample_low * c.high[index];
                high += sample_high * c.high[index];
            };
            add_product(x, 0);
            add_product(x1, 1);
            add_product(x2, 2);
            add_product(y1, 3);
            add_product(y2, 4);

            high += middle >> 16;
            int32_t y;
            if (high >= (SAMPLE_MAX >> 7))
                y = SAMPLE_MAX;
            else if (high <= -(SAMPLE_MAX >> 7))
                y = -SAMPLE_MAX;
            else
                y = high * 128 + (int32_t)(((uint32_t)middle & 0xffff) >> 9);
            error = middle & 0x1ff;

            x2 = x1;
            x1 = x;
            y2 = y1;
            y1 = y;
            *samples = y;
        }

        s = { x1, x2, y1, y2, error };
    }

    // Each ear also hears the speaker on the other side, a little later and duller. That is cancelled by the same sound from
    // the near speaker, whose own way to the other ear needs cancelling too, and so on: a feedback loop. For the difference
    // between the channels it comes down to (1 + h) / (1 - h), with h the way to the other ear. What both channels have in
    // common would need the inverse; leaving it alone instead keeps its sound, and the ratio of the two right.
    void DSP_IN_RAM(processor::run_width)(size_t count)
    {
        const int32_t difference = width_target_ - width_;
        width_ += std::clamp<int32_t>(difference, -WIDTH_STEP, WIDTH_STEP);
        if (width_ == 0)
        {
            std::fill(std::begin(width_buffer_), std::end(width_buffer_), 0);
            width_low_ = width_bass_ = 0;
            return;
        }

        const int32_t amount = width_ >> 1; // Q15, at most half of it, so that it fits in 16 bits
        const int32_t low_pass = width_low_pass_, high_pass = width_high_pass_;
        const size_t delay = width_delay_;
        size_t position = width_position_;
        int32_t low = width_low_, bass = width_bass_;
        for (size_t i = 0; i < count; i++)
        {
            const int32_t side = (left_[i] - right_[i]) >> 1;
            low += multiply(width_buffer_[(position - delay) % WIDTH_BUFFER] - low, low_pass) * 2;
            bass += multiply(low - bass, high_pass) * 2;
            const int32_t added = saturate(multiply(low - bass, amount) * 2);
            width_buffer_[position] = 2 * side + added; // Before and after, together
            position = (position + 1) % WIDTH_BUFFER;
            left_[i] = saturate(left_[i] + added);
            right_[i] = saturate(right_[i] - added);
        }
        width_position_ = position;
        width_low_ = low;
        width_bass_ = bass;
    }

    // Set gain_log2_ for this block, from its level (leveller) and its peak (limiter)
    void DSP_IN_RAM(processor::update_gain)(const int32_t* left, const int32_t* right, size_t count)
    {
        uint64_t energy = 0;
        int32_t peak = 0;
        for (size_t i = 0; i < count; i++)
        {
            const uint32_t l = (uint32_t)(left[i] >> 12); // Full scale 2^14, at most 65535 either way: the square
            const uint32_t r = (uint32_t)(right[i] >> 12); // only fits unsigned
            energy += l * l;
            energy += r * r;
            peak = std::max(peak, std::max(std::abs(left[i]), std::abs(right[i])));
        }

        int32_t target = 0;
        bool loud = true;
        if (slope_ != 0 || boost_ != 0)
        {
            const int64_t block_mean = (int64_t)((energy << 8) / (2 * count));
            mean_square_ += ((block_mean - (int64_t)mean_square_) * mean_factor_) >> 16;
            // Half the log2 of the mean square, less its Q8 and the full scale of 2^14
            const int32_t level = mean_square_ == 0 ? INT32_MIN / 2 : (log2_q16(mean_square_) - 8 * 65536) / 2 - 14 * 65536;

            loud = level >= threshold_;
            if (loud)
                target = boost_ - scale_q16(level - threshold_, slope_);
            else if (level >= gate_ + GATE_FADE)
                target = boost_;
            else if (level > gate_)
                target = (int32_t)((int64_t)boost_ * (level - gate_) / GATE_FADE);
        }

        // Only loud sound is turned down fast. Fading out below the gate, in a pause, is as slow as coming back up
        const int32_t factor = target < gain_log2_ && loud ? attack_factor_ : release_factor_;
        gain_log2_ += scale_q16(target - gain_log2_, factor);

        // The limiter acts at once, and recovers with the release time
        const int32_t limit = peak == 0 ? INT32_MAX : CEILING - (log2_q16((uint32_t)peak) - FULL_SCALE_LOG2 * 65536);
        limited_ = limit < gain_log2_;
        if (limited_)
            gain_log2_ = limit;
    }

    void DSP_IN_RAM(processor::process)(int32_t* samples, size_t num_frames)
    {
        if (bypassed_)
            return;

        while (num_frames > 0)
        {
            const size_t count = std::min(num_frames, BLOCK_FRAMES);
            for (size_t i = 0; i < count; i++)
            {
                left_[i] = multiply(samples[2 * i], preamp_) * 16;
                right_[i] = multiply(samples[2 * i + 1], preamp_) * 16;
            }

            for (size_t band = 0; band < preset_.num_bands; band++)
            {
                for (int channel = 0; channel < 2; channel++)
                {
                    int32_t* const data = channel == 0 ? left_ : right_;
                    if (structures_[band] == structure::peak)
                        run_peak(svf_coefficients_[band], svf_states_[channel][band], data, count);
                    else if (structures_[band] == structure::shelf)
                        run_shelf(svf_coefficients_[band], svf_states_[channel][band], data, count);
                    else
                        run_biquad(coefficients_[band], states_[channel][band], data, count);
                }
            }

            if (width_target_ != 0 || width_ != 0)
                run_width(count);

            // Move to the new gain over the block. When the limiter lowers it, the whole block needs the lower gain
            update_gain(left_, right_, count);
            const uint32_t target = exp2_q23(gain_log2_);
            int32_t gain = (int32_t)(limited_ ? std::min(gain_, target) : gain_);
            const int32_t step = ((int32_t)target - gain) / (int32_t)count;
            for (size_t i = 0; i < count; i++)
            {
                gain += step;
                const int32_t g = gain >> 8; // Q15
                const auto apply = [g](int32_t s) // The limiter keeps the result below full scale
                {
                    return (s >> 16) * g * 2 + (int32_t)(((((uint32_t)s & 0xffff) >> 4) * (uint32_t)g) >> 11);
                };
                samples[2 * i] = apply(left_[i]);
                samples[2 * i + 1] = apply(right_[i]);
            }
            gain_ = target;

            samples += 2 * count;
            num_frames -= count;
        }
        // The width may have faded out. The limiter must have let go too, or the volume would jump
        bypassed_ = flat_ && width_target_ == 0 && width_ == 0 && std::abs(gain_log2_) < SMALL_GAIN;
    }

    float processor::gain_db() const
    {
        return bypassed_ ? 0.0f : (float)(gain_log2_ * DB_PER_OCTAVE / 65536);
    }
}
