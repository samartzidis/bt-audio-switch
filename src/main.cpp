// audio-switch: a Bluetooth speaker input for powered monitors that switches their mains power by relay.
//
// Core 1 runs the Bluetooth stack (A2DP sink) and the I2S audio output (bt::main()).
// Core 0 runs everything else: speaker power, button, LED, and USB (settings page, debug console). The cores exchange
// data only through bt's queues.

#include <cstdio>

#include "pico/stdlib.h"
#include "pico/multicore.h"

#include "board.h"
#include "audio/dsp.h"
#include "bt/bt.h"
#include "button.h"
#include "globals.h"
#include "logger.h"
#include "power_ctrl.h"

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
    // Paired, no source connected:                               a short blink every ~2 s
    // Audio playing and speakers on:                             flashing (250 ms on, 250 ms off)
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
    else if (!g_bt_connected)
        config = led::led_config::blink1;
    else if (audio_playing && g_relay_on)
        config = led::led_config::blink;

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
        { "+ voice boost", 0, 0, { }, { true, -35, 3, 10, -65, 5, 300 }, 6 },
        { "+ 5 sliders and voice boost", 0, 5, { { t::low_shelf, 110, 3, 0.7f }, { t::peak, 250, 3, 0.7f }, { t::peak, 1000, 3, 0.7f }, { t::peak, 3000, 3, 0.7f }, { t::high_shelf, 7000, 3, 0.7f } },
          { true, -35, 3, 10, -65, 5, 300 }, 6 },
        { "+ 4 sharp peaks and voice boost", 0, 4, { { t::peak, 60, 3, 8 }, { t::peak, 250, 3, 8 }, { t::peak, 1000, 3, 8 }, { t::peak, 3000, 3, 8 } },
          { true, -35, 3, 10, -65, 5, 300 }, 6 },
    };
    static dsp::processor processor;
    static int16_t samples[512];
    for (const dsp::preset& p : cases)
    {
        processor.set_preset(p);
        uint32_t total_us = 0;
        for (int run = 0; run < 100; run++)
        {
            for (int i = 0; i < 512; i++)
                samples[i] = (int16_t)((i * 7919 + run * 104729) % 20001 - 10000);
            const uint32_t start = time_us_32();
            processor.process(samples, 256);
            total_us += time_us_32() - start;
        }
        printf("benchmark: %s: %lu us\n", p.name, (unsigned long)(total_us / 100));
    }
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

// Input over USB: commands from the settings page, which are lines starting with '@' (settings.h), and in debug
// builds also single keys. Replies are sent in one piece, so log output can't end up inside them.
static void console_task()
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
    multicore_launch_core1(main_core1);

    while (true)
    {
        const uint32_t now = now_ms();
        bt_event_task(now);
        button_task(now);
        power_task(now);
        led_task(now);
        console_task();
        sleep_ms(LOOP_PERIOD_MS);
    }

    return 0;
}
