#include "cpu_load.h"

#include <algorithm>

#include "pico/stdlib.h"
#include "hardware/sync.h"

namespace cpu_load
{
    namespace
    {
        constexpr uint32_t CALIBRATION_LOOPS = 20000;
        constexpr uint32_t WINDOW_US = 100 * 1000;

        volatile uint32_t g_idle_loops = 0; // Written by the thread only; wraps
        uint32_t g_loop_ps = 0;             // Duration of one loop, picoseconds

        uint32_t g_window_start_us = 0;
        uint32_t g_window_start_loops = 0;
        uint64_t g_total_us = 0;
        uint64_t g_idle_us = 0;
        uint32_t g_peak_pm = 0;
        uint32_t g_recent_pm = 0;

        // In RAM, and the same code when calibrating and when counting, so every loop takes the same time
        void __attribute__((noclone)) __no_inline_not_in_flash_func(count_loops)(uint32_t loops)
        {
            while (loops-- != 0)
                g_idle_loops = g_idle_loops + 1;
        }

        void start_window()
        {
            g_window_start_us = time_us_32();
            g_window_start_loops = g_idle_loops;
        }

        uint32_t load_pm(uint64_t idle_us, uint64_t total_us)
        {
            return total_us == 0 ? 0 : 1000 - (uint32_t)std::min<uint64_t>(1000, idle_us * 1000 / total_us);
        }
    }

    void calibrate()
    {
        const uint32_t irq = save_and_disable_interrupts();
        const uint32_t start = time_us_32();
        count_loops(CALIBRATION_LOOPS);
        const uint32_t elapsed_us = time_us_32() - start;
        restore_interrupts(irq);

        g_loop_ps = (uint32_t)((uint64_t)elapsed_us * 1000000 / CALIBRATION_LOOPS);
        reset();
    }

    void run()
    {
        while (true)
            count_loops(UINT32_MAX);
    }

    void sample()
    {
        const uint32_t elapsed_us = time_us_32() - g_window_start_us;
        if (elapsed_us < WINDOW_US)
            return;

        const uint32_t loops = g_idle_loops - g_window_start_loops;
        const uint32_t idle_us = (uint32_t)((uint64_t)loops * g_loop_ps / 1000000);
        g_total_us += elapsed_us;
        g_idle_us += idle_us;
        g_recent_pm = load_pm(idle_us, elapsed_us);
        g_peak_pm = std::max(g_peak_pm, g_recent_pm);
        start_window();
    }

    report get()
    {
        return { (uint32_t)(g_total_us / 1000), load_pm(g_idle_us, g_total_us), g_peak_pm };
    }

    uint32_t recent_pm()
    {
        return g_recent_pm;
    }

    void reset()
    {
        g_total_us = 0;
        g_idle_us = 0;
        g_peak_pm = 0;
        start_window();
    }
}
