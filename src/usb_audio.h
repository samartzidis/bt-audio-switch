#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

/// @brief Audio from the computer over USB, between the USB stack on core 0 (usb.cpp) and the audio output on core 1
/// (bt.cpp): a ring buffer, and how fast the computer should send so that it stays equally full. Pure logic with no Pico
/// SDK dependency, so it is host-tested (tests/usb_audio_test.cpp).
namespace usb_audio
{
    /// Frames waiting in the ring buffer on average: 11 ms at 48 kHz. The output takes 256 at a time.
    constexpr uint32_t LEVEL = 512;
    /// Frames needed to start: the output takes 1024 at once to fill its own buffers. The rest is the level after a block.
    constexpr uint32_t START_FRAMES = 1024 + LEVEL - 128;
    constexpr uint32_t RING_FRAMES = 4096;     // A power of 2
    constexpr uint32_t PACKET_TIMEOUT_MS = 100; // The computer sends one every ms while it plays, also for silence

    /// The volume as USB has it, in 1/256 dB. The lowest one is silent.
    constexpr int16_t MIN_VOLUME = -50 * 256, MAX_VOLUME = 0, VOLUME_STEP = 256;

    struct statistics
    {
        uint32_t packets;
        uint32_t lost;      // Packets that should have come, by the USB frame number
        uint32_t underruns; // Times the ring buffer ran empty while playing
        uint32_t overruns;  // Times it was full, and audio was skipped
        uint32_t level;     // Average, in frames
        uint32_t feedback;  // Frames per ms the computer was last asked for, 16.16 fixed point
    };

    /// A frame is two samples, left and right, in the format of the sound processing (dsp.h)
    class receiver
    {
    public:
        // Core 0, from the USB stack
        void set_sample_rate(uint32_t sample_rate);
        void open(unsigned bits = 16); // The computer starts a stream. `bits` is only shown
        void close();
        void receive(const int32_t* samples, size_t num_frames, uint32_t now_ms, uint32_t usb_frame);
        /// Frames per ms to ask the computer for, 16.16 fixed point
        uint32_t feedback() const { return feedback_.load(std::memory_order_relaxed); }
        void set_volume(int16_t volume) { volume_.store(volume, std::memory_order_relaxed); }
        int16_t usb_volume() const { return (int16_t)volume_.load(std::memory_order_relaxed); }
        void set_mute(bool mute) { mute_.store(mute, std::memory_order_relaxed); }
        bool is_muted() const { return mute_.load(std::memory_order_relaxed); }

        // Core 1, from the audio output
        /// A stream is open, and there is enough audio to start playing it
        bool is_ready(uint32_t now_ms) const;
        /// Begin with the latest START_FRAMES. They must be there: is_ready()
        void start();
        /// Returns how many frames there were. After running empty it returns none until there are enough again.
        size_t read(int32_t* samples, size_t num_frames);
        /// What was started has been played, or the computer has started another stream
        bool is_finished(uint32_t now_ms) const;
        void stop() { playing_.store(false, std::memory_order_relaxed); }

        // Both
        unsigned bits() const { return bits_.load(std::memory_order_relaxed); }
        uint32_t sample_rate() const { return sample_rate_.load(std::memory_order_relaxed); }
        /// 0..127, as audio_out has it: the gain is the square of it
        uint8_t volume() const;
        statistics stats() const;

    private:
        uint32_t nominal_feedback() const;
        bool is_receiving(uint32_t now_ms) const;

        int32_t ring_[RING_FRAMES][2];
        // Counted up without end, also past 2^32. Each is written by one core only
        std::atomic<uint32_t> head_{ 0 };      // Core 0: received
        std::atomic<uint32_t> tail_{ 0 };      // Core 1: read

        std::atomic<uint32_t> sample_rate_{ 48000 };
        std::atomic<unsigned> bits_{ 16 };
        std::atomic<uint32_t> streams_{ 0 };   // Counts the streams opened
        std::atomic<uint32_t> stream_head_{ 0 }; // head_ when the stream was opened
        std::atomic<bool> is_open_{ false };
        std::atomic<uint32_t> last_packet_ms_{ 0 };
        std::atomic<int32_t> volume_{ -24 * 256 }; // Until the computer sets it: not loud
        std::atomic<bool> mute_{ false };
        std::atomic<uint32_t> feedback_{ 48 << 16 };
        int32_t average_level_ = 0;            // 1/256 frame. Core 0
        bool was_playing_ = false;             // Core 0
        bool first_packet_ = true;             // Core 0
        uint32_t last_usb_frame_ = 0;          // Core 0

        std::atomic<bool> playing_{ false };
        uint32_t playing_stream_ = 0;          // Core 1
        bool waiting_ = false;                 // Core 1: ran empty

        std::atomic<uint32_t> packets_{ 0 }, lost_{ 0 }, underruns_{ 0 }, overruns_{ 0 }, shown_level_{ 0 };
    };

    extern receiver input;
}
