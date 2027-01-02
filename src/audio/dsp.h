#pragma once

#include <cstddef>
#include <cstdint>

/// @brief Equalizer, leveller and limiter for 16-bit stereo audio, in fixed point for the RP2040 (no FPU). Pure logic
/// with no Pico SDK dependency, so it is host-tested (tests/dsp_test.cpp).
///
/// Signal path: preamp -> EQ bands -> width -> leveller -> limiter. Both channels always get the same leveller and limiter gain, so
/// the stereo image doesn't move.
///
/// The leveller makes quiet speech audible next to loud effects: sound up to the threshold is raised by the boost,
/// and above it the output rises only 1 dB for every `ratio` dB of input. Below the gate (hiss, silence) it does nothing.
///
/// The width makes sounds seem to come from beyond the speakers, by cancelling what each ear hears from the speaker on the
/// other side. What is the same in both channels, usually speech, isn't touched, nor is the bass.
namespace dsp
{
    enum class band_type : uint8_t
    {
        peak,       // Boost or cut around the frequency
        low_shelf,  // Boost or cut everything below it
        high_shelf, // Boost or cut everything above it
        high_pass,  // Remove everything below it (no gain)
    };

    struct band
    {
        band_type type;
        float frequency_hz;
        float gain_db; // -12..12
        float q;       // Peak: higher is narrower. Shelf, high-pass: 0.7 for a plain slope
    };

    struct leveller_settings
    {
        bool enabled;
        float threshold_db; // RMS level relative to full scale
        float ratio;
        float boost_db;     // 0..18
        float gate_db;      // The boost fades out from 10 dB above this level down to it
        float attack_ms;    // Turning down when it gets loud
        float release_ms;   // Coming back up when it gets quiet
    };

    constexpr size_t MAX_BANDS = 9;

    struct preset
    {
        const char* name;
        float preamp_db; // -24..12. Without a leveller, cut as much here as the largest boost, to leave room for it
        size_t num_bands;
        band bands[MAX_BANDS];
        leveller_settings leveller;
        float width = 0; // 0..1
    };

    /// The most the bands together raise any frequency, in dB; 0 if they raise nothing. Looks only at each band's own
    /// peak and a few other frequencies, so it can miss a little. Without the preamp and leveller.
    float highest_gain_db(const preset& p);

    // Samples are int32_t with full scale at 2^26, interleaved left and right: room for 24 bits and more below, and 12 dB
    // above. They are rounded only once, for the DAC.
    constexpr int FULL_SCALE_LOG2 = 26;

    void from_16_bit(const int16_t* from, int32_t* to, size_t num_samples);
    void from_24_bit(const uint8_t* from, int32_t* to, size_t num_samples); // 3 bytes each, lowest first
    /// Rounded, and limited to full scale
    int16_t to_16_bit(int32_t sample);
    /// For the DAC, in place: with a gain of 0..32768 (1), full scale is then 2^31. What is above full scale is cut off.
    void to_32_bit(int32_t* samples, size_t num_samples, int32_t gain_q15);
    /// The gain for to_32_bit(): the volume (0..1), and back up by what the preamp cut, as far as the volume leaves room.
    /// So raising a band doesn't make the rest quieter, except near full volume.
    int32_t output_gain_q15(float volume, float preamp_db);

    class processor
    {
    public:
        /// Until a preset is set, audio passes through unchanged.
        void set_preset(const preset& p);
        void set_sample_rate(uint32_t sample_rate);

        /// Process interleaved left/right samples in place.
        void process(int32_t* samples, size_t num_frames);

        /// True while the preset changes nothing: process() returns at once and the audio stays bit-exact.
        bool is_bypassed() const { return bypassed_; }

        /// Current leveller and limiter gain, in dB.
        float gain_db() const;

    private:
        static constexpr size_t BLOCK_FRAMES = 32; // The leveller's gain is updated once per block (0.7 ms)
        static constexpr size_t NUM_COEFFICIENTS = 5;

        // Most bands run as a state-variable filter, which needs only 16-bit coefficients: about a quarter of the
        // multiplications of a biquad. Those are signed 16-bit mantissas, some with a right shift.
        struct svf_coefficients
        {
            int32_t damping, band, low;                   // 1 - 1 / (1 + g (g + k)), g / (1 + g (g + k)), g
            int32_t damping_shift, band_shift, low_shift;
            int32_t mix_input, mix_band, mix_low;         // Q12
        };
        struct svf_state
        {
            int32_t s1, s2;
        };

        // Sharp or very high bands run as a biquad, which can't overflow inside.
        // Coefficients b0 b1 b2 -a1 -a2 in Q25, split into 16-bit halves for the 32-bit multiplier
        struct coefficients
        {
            int32_t high[NUM_COEFFICIENTS];  // Signed
            uint32_t low[NUM_COEFFICIENTS];
        };
        struct biquad_state
        {
            int32_t x1, x2, y1, y2;
            int32_t error; // Rounding error of the last output, fed back: keeps low-frequency bands free of noise
        };

        enum class structure : uint8_t { peak, shelf, biquad };

        static bool design_svf(const band& b, double sample_rate, svf_coefficients* result);
        static void run_peak(const svf_coefficients& c, svf_state& s, int32_t* samples, size_t count);
        static void run_shelf(const svf_coefficients& c, svf_state& s, int32_t* samples, size_t count);
        static coefficients design(const band& b, double sample_rate);
        static void run_biquad(const coefficients& c, biquad_state& s, int32_t* samples, size_t count);
        void run_width(size_t count);
        void configure();
        void update_gain(const int32_t* left, const int32_t* right, size_t count);

        preset preset_ = { };
        uint32_t sample_rate_ = 44100;
        bool bypassed_ = true;
        bool flat_ = true;            // Nothing to do but the width
        size_t configured_bands_ = 0;

        int32_t preamp_ = 0; // Q12
        coefficients coefficients_[MAX_BANDS] = { };
        biquad_state states_[2][MAX_BANDS] = { };
        structure structures_[MAX_BANDS] = { };
        svf_coefficients svf_coefficients_[MAX_BANDS] = { };
        svf_state svf_states_[2][MAX_BANDS] = { };

        // Width, on half the difference between left and right
        static constexpr size_t WIDTH_BUFFER = 16; // A power of 2, longer than the delay at 48 kHz
        int32_t width_target_ = 0;    // Q16
        int32_t width_ = 0;           // Moves to the target in small steps, without clicks
        size_t width_delay_ = 1;      // Samples
        int32_t width_low_pass_ = 0;  // Q15
        int32_t width_high_pass_ = 0; // Q15
        int32_t width_low_ = 0, width_bass_ = 0; // Filter states
        size_t width_position_ = 0;
        int32_t width_buffer_[WIDTH_BUFFER] = { };

        // Leveller and limiter. Levels and gains are log2 of the amplitude in Q16: 65536 is a factor of 2, 6.02 dB
        int32_t threshold_ = 0;
        int32_t gate_ = 0;
        int32_t boost_ = 0;
        int32_t slope_ = 0;           // Q16: gain reduction per level increase above the threshold
        int32_t mean_factor_ = 0;     // Q16 smoothing factors per block
        int32_t attack_factor_ = 0;
        int32_t release_factor_ = 0;
        uint64_t mean_square_ = 0;    // Q8
        int32_t gain_log2_ = 0;
        uint32_t gain_ = 1u << 23;    // Q23, as applied to the last sample
        bool limited_ = false;        // The limiter decided the current block's gain

        int32_t left_[BLOCK_FRAMES];
        int32_t right_[BLOCK_FRAMES];
    };
}
