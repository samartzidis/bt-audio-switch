#include "bootsel_button.h"

#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/gpio.h"
#include "hardware/structs/ioqspi.h"
#include "hardware/structs/sio.h"
#include "hardware/sync.h"

// Adapted from pico-examples' picoboard/button and magicstick's globals::get_bootsel_button().

namespace bootsel_button
{
    namespace
    {
        // Runs from RAM: flash is unavailable while the chip-select line is overridden
        bool __no_inline_not_in_flash_func(read_with_flash_disabled)()
        {
            const uint CS_PIN_INDEX = 1;

            // Interrupt handlers may be in flash, so none may run while flash is cut off
            const uint32_t flags = save_and_disable_interrupts();

            // Set chip select to Hi-Z
            hw_write_masked(&ioqspi_hw->io[CS_PIN_INDEX].ctrl,
                            GPIO_OVERRIDE_LOW << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                            IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);

            // Let the line settle. No sleep functions here: they are in flash.
            for (volatile int i = 0; i < 1000; ++i)
                ;

            // The button pulls the pin low when pressed
            const bool pressed = !(sio_hw->gpio_hi_in & (1u << CS_PIN_INDEX));

            // Restore chip select before anything runs from flash again
            hw_write_masked(&ioqspi_hw->io[CS_PIN_INDEX].ctrl,
                            GPIO_OVERRIDE_NORMAL << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                            IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);

            restore_interrupts(flags);
            return pressed;
        }
    }

    bool pressed()
    {
        multicore_lockout_start_blocking(); // Park core 0 in RAM
        const bool result = read_with_flash_disabled();
        multicore_lockout_end_blocking();
        return result;
    }
}
