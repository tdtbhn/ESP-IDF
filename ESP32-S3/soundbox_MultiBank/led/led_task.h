#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include <stdbool.h>

// LED state-machine task: the ONLY place allowed to drive the RGB LED.
// Other modules report system events; the mapping event -> color lives here.
// See docs/LED_Task_Design.md for the state machine and SRS mapping.

typedef enum {
    // Connectivity (RUNNING mode)
    LED_EVT_NET_UP = 0,        // Wi-Fi connected (got IP)
    LED_EVT_NET_DOWN,          // Wi-Fi lost / connect timeout
    LED_EVT_APP_CONNECTED,     // MQTT/oneM2M session established
    LED_EVT_APP_DISCONNECTED,  // MQTT session lost while network may remain

    // System mode
    LED_EVT_OTA_BEGIN,         // firmware/resource download+update started
    LED_EVT_OTA_END,           // OTA finished without reboot (failure/resource)
    LED_EVT_BANK_CFG_BEGIN,    // bank profile/voice config update started (blue blink like OTA)
    LED_EVT_BANK_CFG_END,      // bank config finished without reboot (failure path)
    LED_EVT_SOFT_OFF_ENTER,    // soft-off boot: only charge status is shown
    LED_EVT_POWEROFF_WAIT,     // shutting down: LED forced off
    LED_EVT_FACTORY_ENTER,     // factory/AT test owns the LED directly

    // Charging (effective in SOFT_OFF mode only)
    LED_EVT_CHARGE_BEGIN,
    LED_EVT_CHARGE_STOP,
    LED_EVT_CHARGE_FULL,
} led_event_t;

// Init GPIOs (led_rgb_init inside), create queue + task.
// Boot state is RUNNING/NO_NET -> red blinking.
void led_task_start(int gpio_r, int gpio_g, int gpio_b, bool active_high);

// Post an event from any task. No-op if the task is not started.
void led_task_post(led_event_t evt);

#ifdef __cplusplus
}
#endif
