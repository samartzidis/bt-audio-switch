#pragma once

#include "pico/stdlib.h"
#include "pico/mutex.h"

#if defined(USE_PICO_W)
    #include "pico/async_context.h"
#endif

class led
{
public: 
    enum class led_config : size_t { off = 0, on, blink, blink1, blink2, blink3, blink4, flicker, flicker_fast };

public:    
    led();
    ~led();
    bool init();
    void deinit();
    void set_config(led_config index);
    bool blink_wait(int count);

private:
#if defined(USE_PICO_W)
    static void led_fn(async_context_t* context, async_at_time_worker_t* worker);
#else
    static bool led_fn(struct repeating_timer* timer);
#endif    
    void set_led_state(bool state);

private:
    size_t tick_count = 0;    
    static uint8_t* led_states[];
    size_t config_index = static_cast<size_t>(led_config::off);
    bool is_init = false;
    bool current_led_state = false;
    bool suppress_config = false;
    mutex_t led_mutex;
#if defined(USE_PICO_W)
    async_at_time_worker_t worker = { };
    async_context_t* ctx = nullptr;
#else
    struct repeating_timer timer;
#endif
};