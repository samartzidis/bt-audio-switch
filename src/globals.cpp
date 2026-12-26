#include "globals.h"

#include "pico/stdlib.h"
#include "pico/bootrom.h"
#include "hardware/watchdog.h"

namespace globals
{
    led g_led;

    // Reboot device to bootsel mode
    void bootsel_mode_reboot()
    {
        reset_usb_boot(0, 0);
    }

    // Reboot device
    void reboot()
    {
        watchdog_enable(1, 1);
        while(1);
    }
}
