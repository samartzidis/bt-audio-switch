#pragma once

#include <cstdint>

/// @brief How busy core 1 is (Bluetooth, SBC decoding, audio output and their interrupts).
///
/// All of core 1's work runs in interrupts (BTstack in the async_context's low-priority one), so its thread has
/// nothing to do. There it counts loop iterations of known length: the time not spent counting is the load.
/// Core 1 only.
namespace cpu_load
{
    struct report
    {
        uint32_t period_ms;  // Time covered: since the last reset()
        uint32_t average_pm; // Load, per mille
        uint32_t peak_pm;    // Highest load in any window of about 100 ms, per mille
    };

    /// Measure the counting loop. Interrupts are off for about 1.5 ms. Call once, before run().
    void calibrate();

    /// Count idle time forever, in place of btstack_run_loop_execute(). Call from core 1's thread.
    void run();

    /// Update the figures. Call every few ms from the BTstack run loop.
    void sample();

    report get();

    /// Load over the latest window of about 100 ms, per mille. Not affected by reset().
    uint32_t recent_pm();
    void reset();
}
