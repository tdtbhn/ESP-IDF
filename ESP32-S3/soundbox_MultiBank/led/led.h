#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include <stdbool.h>

// RGB LED driver: control R/G/B channels independently
// Call once at startup to configure GPIOs (pass -1 to disable a channel)
void led_rgb_init(int gpio_r, int gpio_g, int gpio_b, bool active_high);

typedef enum {
	LED_CH_R = 0,
	LED_CH_G = 1,
	LED_CH_B = 2,
} led_channel_t;

// Steady on/off per channel
void led_on_chan(led_channel_t ch);
void led_off_chan(led_channel_t ch);

// Blink per channel (ms). on_ms==0 or off_ms==0 to stop blinking
void led_blink_chan(led_channel_t ch, uint32_t on_ms, uint32_t off_ms);

// Convenience helpers
void led_off_all(void);

// NOTE: state resolution lives in led_task.h (led_task_post). Do not drive
// these channel APIs from application code outside led_task/factory test.

#ifdef __cplusplus
}
#endif
