/**
 * @file system_led.h
 * @brief System LED module - Status indication LED management
 */

#ifndef SYSTEM_LED_H
#define SYSTEM_LED_H

#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/timers.h"

/* ================== LED STATES ================== */
typedef enum
{
    LED_STATE_OFF = 0,        // LED off - System not ready
    LED_STATE_ON,             // LED on - System ready (WiFi + MQTT OK)
    LED_STATE_BLINK_WAKEWORD, // LED blinking - Wake word detected (500ms cycle for 6s)
} system_led_state_t;

/* ================== FUNCTION PROTOTYPES ================== */

/**
 * @brief Initialize system LED
 * @details Configures GPIO and creates timer for LED control
 */
void system_led_init(void);

/**
 * @brief Set system LED state
 * @param state LED state (OFF, ON, or BLINK_WAKEWORD)
 */
void system_led_set_state(system_led_state_t state);

/**
 * @brief Update system LED based on WiFi and MQTT status
 * @param wifi_connected WiFi connection status
 * @param mqtt_connected MQTT connection status
 */
void system_led_update_status(bool wifi_connected, bool mqtt_connected);

/**
 * @brief Trigger wake word LED blinking (500ms cycle for 6 seconds)
 */
void system_led_wakeword_trigger(void);

#endif /* SYSTEM_LED_H */
