// audio-switch: a Bluetooth speaker input for powered monitors that switches their mains power by relay.
//
// Core 1 runs the Bluetooth stack (A2DP sink) and the I2S audio output (bt::main()).
// Core 0 runs everything else: speaker power, button, LED, and USB (settings page, debug console). The cores exchange
// data only through queues: bt's, and audio_out's for the frequency bars.

#include <cstdio>
#include <cstring>

#include "pico/stdlib.h"
#include "pico/multicore.h"

#include "board.h"
#include "audio/audio_out.h"
#include "audio/dsp.h"
#include "audio/spectrum.h"
#include "bt/bt.h"
#include "button.h"
#include "globals.h"
#include "logger.h"
#include "power_ctrl.h"
#include "usb.h"
#include "usb_audio.h"

////////////////////////////////////////////////////////////////////////////////////////////////////
// Definitions and constants
//
#ifdef USE_STDIO_UART
    constexpr unsigned UART_RX_PIN = 1; // stdio UART0 is on the board defaults: GP0 TX, GP1 RX, 115200 baud
#endif

constexpr uint32_t BUTTON_DEBOUNCE_MS = 30;
constexpr uint32_t LOOP_PERIOD_MS = 5;
// Audio counts as playing (LED flashing) while an audio_signal event arrived this recently. Core 1 sends one
// every bt::SIGNAL_EVENT_INTERVAL_MS (500 ms) while it hears audio, so this allows for two missed events.
constexpr uint32_t AUDIO_PLAYING_TIMEOUT_MS = 1500;

////////////////////////////////////////////////////////////////////////////////////////////////////
// Global variables
//

power_ctrl g_power({ POWER_OFF_DELAY_MS, POWER_MIN_OFF_MS });
button g_button(BUTTON_DEBOUNCE_MS, BUTTON_LONG_PRESS_MS, BUTTON_VERY_LONG_PRESS_MS);

// How far a press still held has got, for the LED: past the long press (source disconnected), past the very
// long press (pairings forgotten)
enum class hold_phase { none, long_press, very_long_press };
hold_phase g_hold_phase = hold_phase::none;
bool g_bt_connected = false;
bool g_relay_on = false;
bool g_discoverable = false;         // New devices can pair (nothing paired yet, or pairing window), from core 1
bool g_bootsel_pressed = false;      // BOOTSEL button state, read on core 1 (bt::event_type::bootsel)
bool g_audio_heard = false;          // An audio_signal event has arrived since boot
uint32_t g_last_audio_signal_ms = 0;

// Frequency bars for the settings page: worked out only while it keeps asking for them
constexpr uint32_t SPECTRUM_WANTED_MS = 500;  // After the last time it asked
constexpr uint32_t SPECTRUM_CURRENT_MS = 200; // Older bars are from before the sound stopped
int32_t g_spectrum_work[2 * spectrum::NUM_FRAMES];
int8_t g_spectrum_db[spectrum::NUM_BARS];
bool g_spectrum_valid = false;
uint32_t g_spectrum_ms = 0;                   // When the last block of audio arrived
bool g_spectrum_wanted = false;
uint32_t g_spectrum_wanted_ms = 0;

// The audio for the bars comes in blocks of half an analysis: each analysis is the newest block and the one before it.
// The blocks are used in turn. Core 1 has two of them, so that no audio is missed in between; the third is the one before.
constexpr size_t SPECTRUM_BLOCK = spectrum::NUM_FRAMES / 2;
constexpr size_t NUM_SPECTRUM_BLOCKS = 3;
uint32_t g_spectrum_blocks[NUM_SPECTRUM_BLOCKS][SPECTRUM_BLOCK];
size_t g_spectrum_next = 0;                   // The next block to lend to core 1
size_t g_spectrum_lent = 0;

////////////////////////////////////////////////////////////////////////////////////////////////////
// Helpers
//

static uint32_t now_ms()
{
    return to_ms_since_boot(get_absolute_time());
}

static void set_relay(bool on)
{
    gpio_put(PIN_RELAY, on == RELAY_ACTIVE_HIGH);
    g_relay_on = on;
}

#ifdef USE_DEBUG_CONSOLE
static void print_status()
{
    printf("main: relay %s, source %s, %s\n", g_relay_on ? "on" : "off",
           g_bt_connected ? "connected" : "not connected", g_discoverable ? "discoverable" : "hidden");
    bt::request_status();
}
#endif

////////////////////////////////////////////////////////////////////////////////////////////////////
// Tasks
//

// Bluetooth events queued by core 1
static void bt_event_task(uint32_t now)
{
    bt::event_t ev;
    while (bt::get_event(&ev))
    {
        switch (ev.type)
        {
            case bt::event_type::connected:
                g_bt_connected = true;
                break;
            case bt::event_type::disconnected:
                g_bt_connected = false;
                break;
            case bt::event_type::stream_started:
                g_power.on_activity(now); // Power up early: the monitors need a moment before audio arrives
                break;
            case bt::event_type::stream_stopped:
                break; // The off delay decides
            case bt::event_type::audio_signal:
                g_power.on_activity(now);
                g_audio_heard = true;
                g_last_audio_signal_ms = now;
                break;
            case bt::event_type::volume:
                break;
            case bt::event_type::discoverable:
                g_discoverable = ev.value != 0;
                break;
            case bt::event_type::bootsel:
                g_bootsel_pressed = ev.value != 0;
                break;
        }
    }
}

static void power_task(uint32_t now)
{
    const bool on = g_power.update(now);
    if (on != g_relay_on)
    {
        dbg_print("main: speakers %s\n", on ? "on" : "off");
        set_relay(on);
    }
}

static void button_task(uint32_t now)
{
    // The BOOTSEL button, or an optional push button on PIN_BUTTON (active low; reads released when not fitted)
    const bool pressed = g_bootsel_pressed || !gpio_get(PIN_BUTTON);
    switch (g_button.update(pressed, now))
    {
        case button::event::short_press:
            dbg_print("main: click, opening the pairing window\n");
            bt::request_pairing_window();
            break;
        case button::event::long_press:
            dbg_print("main: long press, disconnecting the source\n");
            bt::request_disconnect();
            g_hold_phase = hold_phase::long_press;
            break;
        case button::event::very_long_press:
            dbg_print("main: very long press, forgetting all pairings\n");
            bt::request_forget_pairings();
            g_hold_phase = hold_phase::very_long_press;
            break;
        case button::event::none:
            break;
    }
    if (!g_button.is_pressed())
        g_hold_phase = hold_phase::none;
}

static void led_task(uint32_t now)
{
    // Discoverable (nothing paired yet, or pairing window open):  a double blink every ~2.75 s
    // Audio playing and speakers on:                             flashing (250 ms on, 250 ms off)
    // Paired, no source connected:                               a short blink every ~2 s
    // Connected, no audio:                                       steady
    // While the button is held: flicker (125 ms) once the long press (disconnect) is recognised, fast flicker
    // (40 ms) once the very long press (forget pairings) is; back to the above on release.
    const bool audio_playing = g_audio_heard && now - g_last_audio_signal_ms < AUDIO_PLAYING_TIMEOUT_MS;

    led::led_config config = led::led_config::on;
    if (g_hold_phase == hold_phase::long_press)
        config = led::led_config::flicker;
    else if (g_hold_phase == hold_phase::very_long_press)
        config = led::led_config::flicker_fast;
    else if (g_discoverable)
        config = led::led_config::blink2;
    else if (audio_playing && g_relay_on) // Also from the computer, with no source connected
        config = led::led_config::blink;
    else if (!g_bt_connected)
        config = led::led_config::blink1;

    globals::g_led.set_config(config);
}

#ifdef USE_DEBUG_CONSOLE
// The time to process one output buffer (256 frames, 5.8 ms at 44.1 kHz) with different equalizer settings, on core 0
static void run_benchmark()
{
    using t = dsp::band_type;
    static const dsp::preset cases[] = {
        { "leveller only", 0, 0, { }, { true, -35, 3, 10, -65, 5, 300 } },
        { "+ 1 peak", 0, 1, { { t::peak, 1000, 3, 1 } }, { true, -35, 3, 10, -65, 5, 300 } },
        { "+ 5 peaks", 0, 5, { { t::peak, 60, 3, 1 }, { t::peak, 250, 3, 1 }, { t::peak, 1000, 3, 1 }, { t::peak, 3000, 3, 1 }, { t::peak, 9000, 3, 1 } },
          { true, -35, 3, 10, -65, 5, 300 } },
        { "+ 1 shelf", 0, 1, { { t::low_shelf, 200, 3, 0.7f } }, { true, -35, 3, 10, -65, 5, 300 } },
        { "+ 1 sharp peak (biquad)", 0, 1, { { t::peak, 1000, 3, 8 } }, { true, -35, 3, 10, -65, 5, 300 } },
        { "+ 5 sliders", 0, 5, { { t::low_shelf, 110, 3, 0.7f }, { t::peak, 250, 3, 0.7f }, { t::peak, 1000, 3, 0.7f }, { t::peak, 3000, 3, 0.7f }, { t::high_shelf, 7000, 3, 0.7f } },
          { true, -35, 3, 10, -65, 5, 300 } },
        { "+ 5 sliders and 4 sharp peaks", 0, 9, { { t::peak, 60, 3, 8 }, { t::peak, 250, 3, 8 }, { t::peak, 1000, 3, 8 }, { t::peak, 3000, 3, 8 },
            { t::low_shelf, 110, 3, 0.7f }, { t::peak, 250, 3, 0.7f }, { t::peak, 1000, 3, 0.7f }, { t::peak, 3000, 3, 0.7f }, { t::high_shelf, 7000, 3, 0.7f } },
          { true, -35, 3, 10, -65, 5, 300 } },
        { "+ 4 sharp peaks", 0, 4, { { t::peak, 60, 3, 8 }, { t::peak, 250, 3, 8 }, { t::peak, 1000, 3, 8 }, { t::peak, 3000, 3, 8 } },
          { true, -35, 3, 10, -65, 5, 300 } },
    };
    static dsp::processor processor;
    static int32_t samples[512];
    for (const dsp::preset& p : cases)
    {
        processor.set_preset(p);
        uint32_t total_us = 0;
        for (int run = 0; run < 100; run++)
        {
            for (int i = 0; i < 512; i++)
                samples[i] = ((i * 7919 + run * 104729) % 20001 - 10000) * 2048;
            const uint32_t start = time_us_32();
            processor.process(samples, 256);
            total_us += time_us_32() - start;
        }
        printf("benchmark: %s: %lu us\n", p.name, (unsigned long)(total_us / 100));
    }

    static int32_t work[2 * spectrum::NUM_FRAMES];
    int8_t bars[spectrum::NUM_BARS];
    for (size_t i = 0; i < spectrum::NUM_FRAMES; i++)
        work[spectrum::NUM_FRAMES + i] = (int32_t)(i * 7919 * 104729);
    spectrum::analyse(work, 44100, bars); // The first time also makes its tables
    const uint32_t start = time_us_32();
    spectrum::analyse(work, 44100, bars);
    printf("benchmark: frequency bars, on core 0: %lu us\n", (unsigned long)(time_us_32() - start));
}

// Debug builds only: single-key commands typed into the console (USB serial or UART, see DEBUG_STDIO).
//   Esc - reboot into BOOTSEL mode, so a new build can be uploaded without pressing the BOOTSEL button
//   p   - open the pairing window (same as a single click of the button)
//   d   - disconnect the current source (same as a long press)
//   f   - forget all pairings
//   s   - status
//   e   - next sound preset, until a source connects
//   b   - equalizer benchmark
static void console_key(int c)
{
    switch (c)
    {
        case 0x1B: // Esc
            // Terminals also send Esc as the first byte of escape sequences (arrow keys etc.), which arrive
            // back-to-back. Only a lone Esc counts: if more bytes follow, discard the sequence.
            if (getchar_timeout_us(20000) != PICO_ERROR_TIMEOUT)
            {
                while (getchar_timeout_us(2000) != PICO_ERROR_TIMEOUT)
                    ;
                return;
            }
            dbg_print("main: Esc received, rebooting into BOOTSEL mode\n");
            stdio_flush();
            sleep_ms(100); // Let the log line reach the terminal before the reset
            globals::bootsel_mode_reboot();
            break;
        case '\r':
        case '\n':
            break;
        case 'p':
            bt::request_pairing_window();
            break;
        case 'd':
            bt::request_disconnect();
            break;
        case 'f':
            bt::request_forget_pairings();
            break;
        case 's':
            print_status();
            break;
        case 'e':
            bt::request_next_preset();
            break;
        case 'b':
            run_benchmark();
            break;
        default:
            printf("Commands: Esc = BOOTSEL, p = pairing window, d = disconnect source, f = forget pairings, s = status, e = next sound preset, b = equalizer benchmark\n");
            break;
    }
}
#endif

static void spectrum_task(uint32_t now)
{
    static_assert(SPECTRUM_BLOCK % audio_out::CAPTURE_STEP == 0 && audio_out::MAX_CAPTURES == NUM_SPECTRUM_BLOCKS - 1);
    uint32_t sample_rate;
    float cut_db;
    if (g_spectrum_lent > 0 && audio_out::capture_done(&sample_rate, &cut_db))
    {
        const size_t newest = (g_spectrum_next + NUM_SPECTRUM_BLOCKS - g_spectrum_lent) % NUM_SPECTRUM_BLOCKS;
        const size_t previous = (newest + NUM_SPECTRUM_BLOCKS - 1) % NUM_SPECTRUM_BLOCKS;
        g_spectrum_lent--;
        if (now - g_spectrum_ms < SPECTRUM_CURRENT_MS) // Otherwise the previous block is from before a pause
        {
            memcpy(g_spectrum_work + spectrum::NUM_FRAMES, g_spectrum_blocks[previous], sizeof(g_spectrum_blocks[previous]));
            memcpy(g_spectrum_work + spectrum::NUM_FRAMES + SPECTRUM_BLOCK, g_spectrum_blocks[newest], sizeof(g_spectrum_blocks[newest]));
            spectrum::analyse(g_spectrum_work, sample_rate, g_spectrum_db, cut_db);
            g_spectrum_valid = true;
        }
        g_spectrum_ms = now;
    }

    if (now - g_spectrum_ms >= SPECTRUM_CURRENT_MS)
        g_spectrum_valid = false;
    if (now - g_spectrum_wanted_ms >= SPECTRUM_WANTED_MS)
        g_spectrum_wanted = false;

    while (g_spectrum_wanted && g_spectrum_lent < audio_out::MAX_CAPTURES)
    {
        audio_out::start_capture(g_spectrum_blocks[g_spectrum_next], SPECTRUM_BLOCK);
        g_spectrum_next = (g_spectrum_next + 1) % NUM_SPECTRUM_BLOCKS;
        g_spectrum_lent++;
    }
}

// Answers @spectrum: the level of each bar in dB, or an empty list while nothing plays
static void send_spectrum(uint32_t now)
{
    g_spectrum_wanted = true;
    g_spectrum_wanted_ms = now;

    char reply[40 + 4 * spectrum::NUM_BARS];
    int length = snprintf(reply, sizeof(reply), "@{\"t\":\"spectrum\",\"bars\":[");
    for (size_t i = 0; g_spectrum_valid && i < spectrum::NUM_BARS; i++)
        length += snprintf(reply + length, sizeof(reply) - length, "%s%d", i == 0 ? "" : ",", g_spectrum_db[i]);
    snprintf(reply + length, sizeof(reply) - length, "]}\n");
    stdio_put_string(reply, -1, false, true);
}

// Answers @usb: how well audio from the computer arrives, for measurements
static void send_usb_audio()
{
    const usb_audio::statistics s = usb_audio::input.stats();
    char reply[280];
    snprintf(reply, sizeof(reply), "@{\"t\":\"usb\",\"rate\":%lu,\"bits\":%u,\"packets\":%lu,\"lost\":%lu,\"underruns\":%lu,\"overruns\":%lu,"
             "\"level\":%lu,\"feedback\":%lu,\"output_underruns\":%lu,\"stalls\":%lu}\n", (unsigned long)usb_audio::input.sample_rate(), usb_audio::input.bits(),
             (unsigned long)s.packets, (unsigned long)s.lost, (unsigned long)s.underruns, (unsigned long)s.overruns,
             (unsigned long)s.level, (unsigned long)s.feedback, (unsigned long)audio_out::underrun_count(),
             (unsigned long)audio_out::stall_count());
    stdio_put_string(reply, -1, false, true);
}

// Input over USB: commands from the settings page, which are lines starting with '@' (settings.h), and in debug
// builds also single keys. Replies are sent in one piece, so log output can't end up inside them.
static void console_task(uint32_t now)
{
    static char line[bt::SETTINGS_LINE_SIZE];
    static size_t length = 0; // 0: not in a command

    int c;
    while ((c = getchar_timeout_us(0)) != PICO_ERROR_TIMEOUT)
    {
        if (c == '@') // Always starts a command, also after one that was cut off
        {
            line[0] = '@';
            length = 1;
        }
        else if (length == 0)
        {
            #ifdef USE_DEBUG_CONSOLE
                console_key(c);
            #endif
        }
        else if (c == '\n' || c == '\r')
        {
            line[length] = '\0';
            length = 0;
            if (strcmp(line, "@spectrum") == 0)
                send_spectrum(now);
            else if (strcmp(line, "@usb") == 0)
                send_usb_audio();
            else
                bt::request_settings(line);
        }
        else if (length < sizeof(line) - 1)
        {
            line[length++] = (char)c;
        }
        else
        {
            length = 0; // Too long for any command
        }
    }

    if (const char* const reply = bt::settings_reply())
    {
        stdio_put_string(reply, -1, true, false);
        bt::settings_reply_done();
    }
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// Entry points
//

static void main_core1()
{
    bt::main(); // Blocking
}

int main()
{
    // BTstack stores link keys in flash from core 1; that pauses this core through the multicore lockout
    multicore_lockout_victim_init();

    stdio_init_all(); // USB: the settings page and, in debug builds, the console, for which it waits up to 2 s
    #ifdef USE_STDIO_UART
        gpio_pull_up(UART_RX_PIN); // Keep RX idle-high without an adapter so noise isn't read as a command
    #elif !defined(USE_DEBUG_CONSOLE) // The console shouldn't miss the start
        usb::wait_for_speaker();
    #endif

    dbg_print("main: %s %s\n", PRODUCT_STRING, VERSION_STRING);

    // Relay off before the pin becomes an output, so the speakers never blip on at boot
    gpio_init(PIN_RELAY);
    gpio_put(PIN_RELAY, !RELAY_ACTIVE_HIGH);
    gpio_set_dir(PIN_RELAY, GPIO_OUT);

    gpio_init(PIN_BUTTON);
    gpio_set_dir(PIN_BUTTON, GPIO_IN);
    gpio_pull_up(PIN_BUTTON);

    bt::init(); // Queues, before core 1 can use them
    audio_out::init_capture();
    multicore_launch_core1(main_core1);

    while (true)
    {
        const uint32_t now = now_ms();
        bt_event_task(now);
        button_task(now);
        power_task(now);
        led_task(now);
        spectrum_task(now);
        console_task(now);
        #ifndef USE_STDIO_UART
            usb::task(bt::usb_speaker(), now);
        #endif
        sleep_ms(LOOP_PERIOD_MS);
    }

    return 0;
}
