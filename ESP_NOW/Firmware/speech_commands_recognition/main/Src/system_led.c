/**
 * @file system_led.c
 * @brief System LED module implementation
 */

#include "system_led.h"
#include "app_config.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "[SYS_LED]";

/* ================== GLOBAL VARIABLES ================== */
static system_led_state_t g_led_current_state = LED_STATE_OFF;
static bool g_wifi_connected = false;
static bool g_mqtt_connected = false;
static esp_timer_handle_t g_blink_timer = NULL;
static esp_timer_handle_t g_wakeword_timeout_timer = NULL;
static bool g_blink_led_on = false;

/* ================== TIMER CALLBACKS ================== */

/**
 * @brief Blink timer callback - Toggle LED every 500ms
 */
static void blink_timer_callback(void *arg)
{
    g_blink_led_on = !g_blink_led_on;
    gpio_set_level(GPIO_LED, g_blink_led_on ? 1 : 0);
}

/**
 * @brief Wake word timeout callback - Stop blinking after 6 seconds
 */
static void wakeword_timeout_callback(void *arg)
{
    // Stop blinking
    if (g_blink_timer != NULL)
    {
        esp_timer_stop(g_blink_timer);
    }

    // Restore LED state based on WiFi/MQTT status
    if (g_wifi_connected && g_mqtt_connected)
    {
        gpio_set_level(GPIO_LED, 1);
        g_led_current_state = LED_STATE_ON;
    }
    else
    {
        gpio_set_level(GPIO_LED, 0);
        g_led_current_state = LED_STATE_OFF;
    }

    ESP_LOGI(TAG, "Wake word LED timeout - Restored to %s",
             g_led_current_state == LED_STATE_ON ? "ON" : "OFF");
}

/* ================== PUBLIC FUNCTIONS ================== */

/**
 * @brief Initialize system LED
 */
void system_led_init(void)
{
    // Configure GPIO
    gpio_set_direction(GPIO_LED, GPIO_MODE_OUTPUT);
    gpio_set_level(GPIO_LED, 0);

    // Create blink timer (500ms period)
    const esp_timer_create_args_t blink_timer_args = {
        .callback = &blink_timer_callback,
        .name = "led_blink"};

    esp_err_t err = esp_timer_create(&blink_timer_args, &g_blink_timer);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to create blink timer");
    }

    // Create wake word timeout timer (6 seconds one-shot)
    const esp_timer_create_args_t timeout_timer_args = {
        .callback = &wakeword_timeout_callback,
        .name = "wakeword_timeout"};

    err = esp_timer_create(&timeout_timer_args, &g_wakeword_timeout_timer);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to create timeout timer");
    }

    ESP_LOGI(TAG, "System LED initialized");
}

/**
 * @brief Set system LED state
 */
void system_led_set_state(system_led_state_t state)
{
    if (g_led_current_state == state && state != LED_STATE_BLINK_WAKEWORD)
    {
        return; // No change needed
    }

    // Stop any ongoing timers
    if (g_blink_timer != NULL)
    {
        esp_timer_stop(g_blink_timer);
    }
    if (g_wakeword_timeout_timer != NULL)
    {
        esp_timer_stop(g_wakeword_timeout_timer);
    }

    g_led_current_state = state;

    switch (state)
    {
    case LED_STATE_OFF:
        gpio_set_level(GPIO_LED, 0);
        ESP_LOGI(TAG, "LED State: OFF");
        break;

    case LED_STATE_ON:
        gpio_set_level(GPIO_LED, 1);
        ESP_LOGI(TAG, "LED State: ON");
        break;

    case LED_STATE_BLINK_WAKEWORD:
        // Start blinking at 500ms interval
        g_blink_led_on = true;
        gpio_set_level(GPIO_LED, 1);
        esp_timer_start_periodic(g_blink_timer, 500000); // 500ms in microseconds

        // Start 6-second timeout
        esp_timer_start_once(g_wakeword_timeout_timer, 6000000); // 6s in microseconds
        ESP_LOGI(TAG, "LED State: BLINK (Wake Word)");
        break;

    default:
        ESP_LOGW(TAG, "Unknown LED state");
        break;
    }
}

/**
 * @brief Update system LED based on WiFi and MQTT status
 */
void system_led_update_status(bool wifi_connected, bool mqtt_connected)
{
    g_wifi_connected = wifi_connected;
    g_mqtt_connected = mqtt_connected;

    // Don't override wake word blinking
    if (g_led_current_state == LED_STATE_BLINK_WAKEWORD)
    {
        return;
    }

    // Update LED based on connection status
    if (wifi_connected && mqtt_connected)
    {
        system_led_set_state(LED_STATE_ON);
    }
    else
    {
        system_led_set_state(LED_STATE_OFF);
    }
}

/**
 * @brief Trigger wake word LED blinking
 */
void system_led_wakeword_trigger(void)
{
    system_led_set_state(LED_STATE_BLINK_WAKEWORD);
}
