// Host unit tests for the audio from the computer (usb_audio.cpp). Run with tests/run_tests.sh.

#include "usb_audio.h"

#include <algorithm>
#include <cstdio>
#include <memory>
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

using usb_audio::receiver;

/// The frame with this number, different in both channels
static void add_frame(std::vector<int32_t>& samples, uint32_t number)
{
    samples.push_back((int32_t)number);
    samples.push_back(-(int32_t)number);
}

/// A computer that sends what it is asked for, and an output with its own clock. Every frame is its number, so that
/// missing and repeated ones are noticed.
struct simulation
{
    std::unique_ptr<receiver> r = std::make_unique<receiver>();
    double output_rate;
    uint32_t ms = 0;
    uint32_t sent = 0;        // Frames
    double owed = 0;          // Frames the computer still has to send
    double output_owed = 0;   // Frames the output has played since its last block
    uint32_t expected = 0;    // Next frame to be read
    bool any_read = false;
    int breaks = 0;           // Places where the audio doesn't continue
    bool playing = false;
    bool obeys = true;        // The computer follows the feedback

    explicit simulation(double rate) : output_rate(rate) { }

    void take(size_t count)
    {
        std::vector<int32_t> block(2 * count);
        const size_t n = r->read(block.data(), count);
        for (size_t i = 0; i < n; i++)
        {
            if (any_read && (block[2 * i] != (int32_t)expected || block[2 * i + 1] != -(int32_t)expected))
                breaks++;
            expected = (uint32_t)block[2 * i] + 1;
            any_read = true;
        }
    }

    void step(bool send = true)
    {
        ms++;
        if (send)
        {
            owed += obeys ? r->feedback() / 65536.0 : r->sample_rate() / 1000.0;
            std::vector<int32_t> packet;
            for (; owed >= 1; owed--)
                add_frame(packet, sent++);
            r->receive(packet.data(), packet.size() / 2, ms, ms & 0x7FF);
        }
        if (!playing && ms % 20 == 0 && r->is_ready(ms))
        {
            r->start();
            playing = true;
            for (int i = 0; i < 4; i++)
                take(256);
        }
        if (playing)
        {
            output_owed += output_rate / 1000;
            while (output_owed >= 256)
            {
                output_owed -= 256;
                take(256);
            }
        }
    }
};

static void test_steady_playing()
{
    for (const uint32_t rate : { 44100u, 48000u })
        for (const double drift : { 1.0, 1.0005, 0.9995 }) // Crystals differ by less than 0.05 %
        {
            simulation s(rate * drift);
            s.r->set_sample_rate(rate);
            s.r->open();
            for (int i = 0; i < 120000; i++)
                s.step();
            const usb_audio::statistics stats = s.r->stats();
            CHECK(s.playing && s.breaks == 0);
            CHECK(stats.underruns == 0 && stats.overruns == 0 && stats.lost == 0 && stats.packets == 120000);
            CHECK(stats.level > usb_audio::LEVEL - 100 && stats.level < usb_audio::LEVEL + 100);
            const double asked = stats.feedback / 65536.0 * 1000;
            CHECK(asked > rate * drift * 0.9998 && asked < rate * drift * 1.0002);
        }
}

static void test_late_packets()
{
    // Nothing for 5 ms now and then, and the packets afterwards: the buffer covers it
    simulation s(48000);
    s.r->open();
    for (int i = 0; i < 20000; i++)
    {
        const bool hold = s.playing && i % 500 < 5;
        s.step(!hold);
        if (s.playing && i % 500 == 4)
            s.owed += 5 * 48;
        if (s.owed > 300)
            s.owed = 300;
    }
    CHECK(s.breaks == 0 && s.r->stats().underruns == 0);
    CHECK(s.r->stats().lost > 0); // Seen by the frame numbers
}

static void test_running_empty()
{
    simulation s(48000);
    s.r->open();
    for (int i = 0; i < 1000; i++)
        s.step();
    for (int i = 0; i < 60; i++)
        s.step(false);
    CHECK(s.r->stats().underruns == 1);
    for (int i = 0; i < 5000; i++)
        s.step();
    CHECK(s.r->stats().underruns == 1 && s.r->stats().overruns == 0); // It waits for enough audio, so only once

    // A computer that sends too fast and ignores what it is asked for
    simulation fast(48000 * 0.99);
    fast.obeys = false;
    fast.r->open();
    for (int i = 0; i < 20000; i++)
        fast.step();
    CHECK(fast.r->stats().overruns > 0 && fast.r->stats().underruns == 0);
}

static void test_start_and_end()
{
    receiver& r = *std::make_unique<receiver>().release();
    CHECK(!r.is_ready(0) && r.sample_rate() == 48000 && r.feedback() == 48u << 16);
    std::vector<int32_t> block(2 * 1024);
    uint32_t ms = 0, number = 0;
    const auto send = [&](int packets) {
        for (int i = 0; i < packets; i++)
        {
            std::vector<int32_t> packet;
            for (int frame = 0; frame < 48; frame++)
                add_frame(packet, number++);
            r.receive(packet.data(), 48, ms, ms & 0x7FF);
            ms++;
        }
    };
    r.open();
    send(29);
    CHECK(!r.is_ready(ms));
    send(1);
    CHECK(r.is_ready(ms));
    CHECK(!r.is_ready(ms + 200)); // The computer stopped sending
    send(1000);                   // Longer than the buffer: starts with the latest
    CHECK(r.is_ready(ms));
    r.start();
    CHECK(r.read(block.data(), 1024) == 1024 && block[0] == (int32_t)(number - usb_audio::START_FRAMES));
    CHECK(!r.is_finished(ms));

    // The end is played, and doesn't count as running empty
    r.close();
    CHECK(!r.is_finished(ms) && !r.is_ready(ms));
    CHECK(r.read(block.data(), 256) == 256 && !r.is_finished(ms));
    CHECK(r.read(block.data(), 256) == 128 && block[2 * 127] == (int32_t)number - 1);
    CHECK(r.is_finished(ms) && r.stats().underruns == 0);
    r.stop();

    // A new stream needs audio of its own, and ends the one playing
    CHECK(r.bits() == 16);
    r.open(24);
    CHECK(!r.is_ready(ms) && r.bits() == 24);
    send(30);
    CHECK(r.is_ready(ms) && r.stats().lost == 0);
    r.start();
    CHECK(!r.is_finished(ms));
    r.set_sample_rate(48000);
    CHECK(!r.is_finished(ms)); // No change
    r.set_sample_rate(44100);
    CHECK(r.is_finished(ms) && !r.is_ready(ms) && r.bits() == 24 && r.feedback() == (uint32_t)(44.1 * 65536));
    delete &r;
}

static void test_volume()
{
    const std::unique_ptr<receiver> r = std::make_unique<receiver>();
    CHECK(r->volume() == 32); // -24 dB, until the computer sets it
    r->set_volume(0);
    CHECK(r->volume() == 127);
    r->set_volume(-12 * 256);
    CHECK(r->volume() == 64);
    r->set_mute(true);
    CHECK(r->volume() == 0 && r->is_muted() && r->usb_volume() == -12 * 256);
    r->set_mute(false);
    r->set_volume(usb_audio::MIN_VOLUME + 256);
    CHECK(r->volume() > 0);
    r->set_volume(usb_audio::MIN_VOLUME);
    CHECK(r->volume() == 0);
}

int main()
{
    test_steady_playing();
    test_late_packets();
    test_running_empty();
    test_start_and_end();
    test_volume();

    std::printf("usb_audio: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
