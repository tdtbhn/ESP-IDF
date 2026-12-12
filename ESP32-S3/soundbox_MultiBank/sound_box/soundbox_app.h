#pragma once
#include "esp_err.h"
#include "esp_peripherals.h"
// For QueueHandle_t
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#ifdef __cplusplus
extern "C" {
#endif

// Opaque app handle
typedef void* soundbox_app_handle_t;

// Initialize SPIFFS, audio board, buttons, MQTT, battery service and app tasks.
// Call after network is up.
esp_err_t soundbox_app_start(esp_periph_set_handle_t set);

// Optional lightweight wrapper lifecycle (used by internal helpers)
soundbox_app_handle_t soundbox_app_create(esp_periph_set_handle_t set);
QueueHandle_t soundbox_app_get_queue(soundbox_app_handle_t h);
void soundbox_app_destroy(soundbox_app_handle_t h);

#ifdef __cplusplus
}
#endif
