#include "spectrum.h"

#include <algorithm>
#include <cmath>

#if PICO_ON_DEVICE
    #include "pico.h"
    #define SPECTRUM_IN_RAM(name) __not_in_flash_func(name) // Also keeps the flash cache free for the audio on core 1
#else
    #define SPECTRUM_IN_RAM(name) name
#endif

// How it works
//
// The left channel is the real part and the right one the imaginary part of one complex FFT. The powers at a frequency
// and at its negative then add up to twice the sum of both channels' powers, which is all the bars need.
//
// Everything is 32-bit fixed point. The loudest sample is first scaled to just below 2^15, so quiet sound keeps its
// precision, and each FFT stage halves its results, so no value ever grows beyond 2^15 * sqrt(2).

namespace spectrum
{
    namespace
    {
        constexpr size_t N = NUM_FRAMES;
        static_assert((N & (N - 1)) == 0);

        int16_t g_sine[N * 3 / 4 + 1]; // sin(2 pi i / N) in Q14. The cosine starts at N / 4

        void make_sine_table()
        {
            for (size_t i = 0; i <= N * 3 / 4; i++)
                g_sine[i] = (int16_t)std::lround(16384 * std::sin(2 * 3.14159265f * (float)i / (float)N));
        }

        // Spreads the audio over the whole buffer (real, imaginary, ...), fades it in and out (Hann window) and scales it.
        // Returns by how many bits it was scaled up, or -1 for silence
        int SPECTRUM_IN_RAM(prepare)(int32_t* work)
        {
            const int16_t* const cosine = g_sine + N / 4;
            uint32_t bits = 0;
            for (size_t i = 0; i < N; i++)
            {
                const uint32_t frame = (uint32_t)work[N + i]; // Read before its place is written
                const int32_t window = (16384 - cosine[std::min(i, N - i)]) >> 1;
                const int32_t left = (int16_t)(frame & 0xffff) * window;
                const int32_t right = (int16_t)(frame >> 16) * window;
                work[2 * i] = left;
                work[2 * i + 1] = right;
                bits |= (uint32_t)(left < 0 ? ~left : left) | (uint32_t)(right < 0 ? ~right : right);
            }
            if (bits == 0)
                return -1;

            const int shift = 17 - __builtin_clz(bits); // To 15 bits and the sign
            for (size_t i = 0; i < 2 * N; i++)
                work[i] = shift >= 0 ? work[i] >> shift : work[i] * (1 << -shift);
            return 14 - shift;
        }

        void SPECTRUM_IN_RAM(transform)(int32_t* x)
        {
            for (size_t i = 1, j = 0; i < N; i++) // Bit-reversed order
            {
                size_t bit = N >> 1;
                for (; j & bit; bit >>= 1)
                    j ^= bit;
                j ^= bit;
                if (i < j)
                {
                    std::swap(x[2 * i], x[2 * j]);
                    std::swap(x[2 * i + 1], x[2 * j + 1]);
                }
            }

            for (size_t half = 1; half < N; half *= 2)
            {
                for (size_t k = 0; k < half; k++)
                {
                    const size_t angle = k * (N / 2 / half);
                    const int32_t s = g_sine[angle], c = g_sine[angle + N / 4];
                    for (int32_t* a = x + 2 * k; a < x + 2 * N; a += 4 * half)
                    {
                        int32_t* const b = a + 2 * half;
                        const int32_t re = b[0] * c + b[1] * s, im = b[1] * c - b[0] * s;
                        const int32_t a_re = a[0] * 16384 + 16384, a_im = a[1] * 16384 + 16384; // Rounds the halving
                        a[0] = (a_re + re) >> 15;
                        a[1] = (a_im + im) >> 15;
                        b[0] = (a_re - re) >> 15;
                        b[1] = (a_im - im) >> 15;
                    }
                }
            }
        }

        uint32_t power(const int32_t* x, size_t bin)
        {
            return (uint32_t)(x[2 * bin] * x[2 * bin]) + (uint32_t)(x[2 * bin + 1] * x[2 * bin + 1]);
        }
    }

    void analyse(int32_t* work, uint32_t sample_rate, int8_t* bars_db, float cut_db)
    {
        if (g_sine[N / 4] == 0)
            make_sine_table();

        std::fill(bars_db, bars_db + NUM_BARS, (int8_t)FLOOR_DB);
        const int scaled_up = prepare(work);
        if (scaled_up < 0 || sample_rate == 0)
            return;
        transform(work);

        // The window leaves 3/8 of the power. 1/256: the parts of a bin below
        const float full_scale_db = 10 * std::log10(256 * 0.375f * 32768 * 32768) + 20 * std::log10(2.0f) * (float)scaled_up;
        const auto edge = [&](size_t i) { return (uint32_t)((uint64_t)EDGES_HZ[i] * N * 256 / sample_rate) + 128; };
        for (size_t bar = 0; bar < NUM_BARS; bar++)
        {
            // In 1/256 of a bin; bin k reaches from k * 256 to k * 256 + 255. The narrowest bars share theirs
            const uint32_t from = edge(bar), to = std::min<uint32_t>(edge(bar + 1), N / 2 * 256);
            uint64_t sum = 0;
            for (uint32_t bin = from / 256; bin * 256 < to; bin++)
            {
                const uint32_t part = std::min(to, (bin + 1) * 256) - std::max(from, bin * 256);
                sum += ((uint64_t)power(work, bin) + power(work, N - bin)) * part;
            }
            if (sum != 0)
                bars_db[bar] = (int8_t)std::lround(std::clamp<float>(10 * std::log10((float)sum) - full_scale_db + cut_db, FLOOR_DB, 40));
        }
    }
}
