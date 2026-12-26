#include "led.h"

#include <stdlib.h>
#include <cstdint>
#include <cstddef>
#include <string.h>

#include "pico/stdlib.h"
#include "globals.h"
#include "logger.h"


#if defined(USE_PICO_W)
    #include "pico/cyw43_arch.h"
#endif

#define ROW(...) (uint8_t[]) { __VA_ARGS__, UINT8_MAX  }

// One step per TICK_MS (125 ms), except for patterns listed in tick_ms_for()
static constexpr uint32_t TICK_MS = 125;
static constexpr uint32_t FAST_TICK_MS = 40;

uint8_t* led::led_states[] = {
    ROW( 0 ), // off
    ROW( 1 ), // on
    ROW( 1, 1, 0, 0 ), // blink: 250 ms on, 250 ms off
    ROW( 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 ), // blink1
    ROW( 1, 1, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 ), // blink2
    ROW( 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 ), // blink3
    ROW( 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 ), // blink4
    ROW( 1, 0 ), // flicker: 125 ms on, 125 ms off
    ROW( 1, 0 ), // flicker_fast: 40 ms on, 40 ms off (FAST_TICK_MS)
};

// Step length of a pattern
static uint32_t tick_ms_for(size_t config_index)
{
    return config_index == static_cast<size_t>(led::led_config::flicker_fast) ? FAST_TICK_MS : TICK_MS;
}

led::led()
{
    mutex_init(&led_mutex);
}

led::~led()
{
}

bool led::init()
{
    if (is_init)
        return true;
    
    current_led_state = false;

#if defined(USE_PICO_W)
    // Calling this, ensures that calling cyw43_arch_async_context() returns non-null
    cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, current_led_state);
    
    this->worker.do_work = led_fn;
    this->worker.user_data = this;
    this->ctx = cyw43_arch_async_context();

    if (this->ctx == nullptr)
    {
        dbg_print("led::init() failed, cyw43_arch_async_context() returned nullptr\n");
        return false;
    }

    async_context_add_at_time_worker_in_ms(ctx, &worker, TICK_MS);
#else
    gpio_init(PICO_DEFAULT_LED_PIN);
    gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);

    gpio_put(PICO_DEFAULT_LED_PIN, current_led_state);

    add_repeating_timer_ms(TICK_MS, led_fn, this, &timer);
#endif

    is_init = true;
    return true;
}

void led::deinit()
{
    if (!is_init)
        return;
    is_init = false;
    
    #if defined(USE_PICO_W)
        async_context_remove_at_time_worker(ctx, &worker);
    #else
        cancel_repeating_timer(&timer);
    #endif
}

void led::set_config(led_config index)
{
    if (static_cast<size_t>(index) == this->config_index)
        return;

    this->config_index = static_cast<size_t>(index); 
    this->tick_count = 0;
}

bool led::blink_wait(int count)
{
    if(mutex_try_enter(&led_mutex, nullptr))
    {
        suppress_config = true;

        for (int k = 0; k < count; k++)
        {
            set_led_state(false);
            sleep_ms(125);
            set_led_state(true);
            sleep_ms(125);
        }

        suppress_config = false; 

        mutex_exit(&led_mutex);
        return true;
    }
    
    return false;
}

#if defined(USE_PICO_W)
void led::led_fn(async_context_t* context, async_at_time_worker_t* worker)
    {            
        led* this_ = (led*)(worker->user_data);

        uint8_t state = this_->led_states[this_->config_index][this_->tick_count];
        if (state == UINT8_MAX) // reached end of array?
        {
            // Reset tick_count
            this_->tick_count = 0;
            state = this_->led_states[this_->config_index][this_->tick_count];
        }

        if (!this_->suppress_config)
            this_->set_led_state(state);
        this_->tick_count++;

        async_context_add_at_time_worker_in_ms(context, worker, tick_ms_for(this_->config_index));
    }
#else
    bool led::led_fn(struct repeating_timer* timer)
    {
        led* this_ = (led*)(timer->user_data);

        uint8_t state = this_->led_states[this_->config_index][this_->tick_count];
        if (state == UINT8_MAX) // reached end of array?
        {
            // Reset tick_count
            this_->tick_count = 0;
            state = this_->led_states[this_->config_index][this_->tick_count];
        }

        if (!this_->suppress_config)
            this_->set_led_state(state);
        this_->tick_count++;

        timer->delay_us = (int64_t)tick_ms_for(this_->config_index) * 1000; // Next step's length
        return true;
    }
#endif

void led::set_led_state(bool state)
{
    if (!is_init || state == current_led_state)
        return;

#if defined(USE_PICO_W)
    cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, state);    
#else
    gpio_put(PICO_DEFAULT_LED_PIN, state);
#endif

    current_led_state = state;
}


