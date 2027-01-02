#include "usb_audio.h"

#include <algorithm>
#include <cmath>

namespace usb_audio
{
    namespace
    {
        constexpr uint32_t USB_FRAME_MASK = 0x7FF; // The frame number has 11 bits
        constexpr int32_t AVERAGE_PACKETS = 64;    // The level goes up and down with every block the output takes
        // Correction in 1/65536 frame per ms, for each frame too many or too few: a difference is gone in a few seconds.
        // At most half a frame per ms: packets may not differ by more than one frame
        constexpr int32_t CORRECTION = 32;
        constexpr int32_t MAX_CORRECTION = 1 << 15;

        // Only the core that owns the counter calls this (the RP2040 has no atomic add)
        void count(std::atomic<uint32_t>& counter, uint32_t n = 1)
        {
            counter.store(counter.load(std::memory_order_relaxed) + n, std::memory_order_relaxed);
        }
    }

    receiver input;

    uint32_t receiver::nominal_feedback() const
    {
        return (uint32_t)(((uint64_t)sample_rate() << 16) / 1000);
    }

    void receiver::set_sample_rate(uint32_t sample_rate)
    {
        if (sample_rate == this->sample_rate())
            return;
        sample_rate_.store(sample_rate, std::memory_order_relaxed);
        if (is_open_.load(std::memory_order_relaxed))
            open(bits()); // Another stream, for the output
    }

    void receiver::open(unsigned bits)
    {
        bits_.store(bits, std::memory_order_relaxed);
        first_packet_ = true;
        was_playing_ = false;
        feedback_.store(nominal_feedback(), std::memory_order_relaxed);
        stream_head_.store(head_.load(std::memory_order_relaxed), std::memory_order_relaxed);
        count(streams_);
        is_open_.store(true, std::memory_order_release);
    }

    void receiver::close()
    {
        is_open_.store(false, std::memory_order_release);
    }

    void receiver::receive(const int32_t* samples, size_t num_frames, uint32_t now_ms, uint32_t usb_frame)
    {
        // Always the latest audio: when nobody reads it, the oldest is overwritten
        const uint32_t head = head_.load(std::memory_order_relaxed);
        for (size_t i = 0; i < num_frames; i++)
        {
            int32_t* const frame = ring_[(head + i) % RING_FRAMES];
            frame[0] = samples[2 * i];
            frame[1] = samples[2 * i + 1];
        }
        head_.store(head + (uint32_t)num_frames, std::memory_order_release);
        last_packet_ms_.store(now_ms, std::memory_order_relaxed);

        count(packets_);
        if (!first_packet_)
            count(lost_, (usb_frame - last_usb_frame_ - 1) & USB_FRAME_MASK);
        first_packet_ = false;
        last_usb_frame_ = usb_frame;

        const bool playing = playing_.load(std::memory_order_relaxed);
        if (playing)
        {
            const int32_t level = (int32_t)std::min(head + (uint32_t)num_frames - tail_.load(std::memory_order_relaxed), RING_FRAMES);
            if (!was_playing_)
                average_level_ = (int32_t)LEVEL * 256;
            average_level_ += (level * 256 - average_level_) / AVERAGE_PACKETS;
            const int32_t correction = ((int32_t)LEVEL * 256 - average_level_) * CORRECTION / 256;
            feedback_.store(nominal_feedback() + (uint32_t)std::clamp(correction, -MAX_CORRECTION, MAX_CORRECTION), std::memory_order_relaxed);
            shown_level_.store((uint32_t)average_level_ / 256, std::memory_order_relaxed);
        }
        else
        {
            feedback_.store(nominal_feedback(), std::memory_order_relaxed);
        }
        was_playing_ = playing;
    }

    bool receiver::is_receiving(uint32_t now_ms) const
    {
        // Signed: the packet may have come just after now_ms was read
        return is_open_.load(std::memory_order_acquire) &&
               (int32_t)(now_ms - last_packet_ms_.load(std::memory_order_relaxed)) < (int32_t)PACKET_TIMEOUT_MS;
    }

    bool receiver::is_ready(uint32_t now_ms) const
    {
        return is_receiving(now_ms) &&
               head_.load(std::memory_order_acquire) - stream_head_.load(std::memory_order_relaxed) >= START_FRAMES;
    }

    void receiver::start()
    {
        playing_stream_ = streams_.load(std::memory_order_relaxed);
        waiting_ = false;
        tail_.store(head_.load(std::memory_order_acquire) - START_FRAMES, std::memory_order_relaxed);
        playing_.store(true, std::memory_order_relaxed);
    }

    size_t receiver::read(int32_t* samples, size_t num_frames)
    {
        const uint32_t head = head_.load(std::memory_order_acquire);
        uint32_t tail = tail_.load(std::memory_order_relaxed);
        if (head - tail > RING_FRAMES)
        {
            count(overruns_);
            tail = head - LEVEL;
        }

        const uint32_t available = head - tail;
        size_t n = 0;
        if (!waiting_ || available >= LEVEL)
        {
            waiting_ = available < num_frames;
            if (waiting_ && is_open_.load(std::memory_order_relaxed)) // Otherwise it is the end
                count(underruns_);
            n = std::min<size_t>(available, num_frames);
            for (size_t i = 0; i < n; i++)
            {
                const int32_t* const frame = ring_[(tail + i) % RING_FRAMES];
                samples[2 * i] = frame[0];
                samples[2 * i + 1] = frame[1];
            }
        }
        tail_.store(tail + (uint32_t)n, std::memory_order_relaxed);
        return n;
    }

    bool receiver::is_finished(uint32_t now_ms) const
    {
        if (playing_stream_ != streams_.load(std::memory_order_relaxed))
            return true;
        return !is_receiving(now_ms) && (waiting_ || head_.load(std::memory_order_relaxed) == tail_.load(std::memory_order_relaxed));
    }

    uint8_t receiver::volume() const
    {
        const int16_t volume = usb_volume();
        if (is_muted() || volume <= MIN_VOLUME)
            return 0;
        return (uint8_t)std::min(127L, lroundf(127 * powf(10.0f, volume / 256.0f / 40)));
    }

    statistics receiver::stats() const
    {
        return { packets_.load(std::memory_order_relaxed), lost_.load(std::memory_order_relaxed),
                 underruns_.load(std::memory_order_relaxed), overruns_.load(std::memory_order_relaxed),
                 shown_level_.load(std::memory_order_relaxed), feedback() };
    }
}
