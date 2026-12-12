#include "soundbox_app.h"
#include "esp_log.h"
#include "board.h"
#include "audio_hal.h"
#include "periph_spiffs.h"
#include "soundbox_buttons.h"
#include "soundbox_audio_res.h"
#include "battery_service.h"
#include "voltage_monitor.h"
#include <sys/stat.h>
#include <sys/types.h>

// Reuse types from main implementation
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/gpio.h"

typedef struct {
    QueueHandle_t proc_q;
    QueueHandle_t btn_q;
} soundbox_app_t;

extern void speak_battery_percent(int percent);
extern void speak_transaction_amount(int amount);
extern void volume_load_apply(void);
extern void volume_apply_save(int new_vol);

static const char *TAG = "SB_APP";

soundbox_app_handle_t soundbox_app_create(esp_periph_set_handle_t set)
{
    // Mount SPIFFS if not already
    periph_spiffs_cfg_t spiffs_cfg = {
        .root = "/spiffs",
        .partition_label = NULL,
        .max_files = 5,
        .format_if_mount_failed = true
    };
    esp_periph_handle_t spiffs = periph_spiffs_init(&spiffs_cfg);
    esp_periph_start(set, spiffs);
    while (!periph_spiffs_is_mounted(spiffs)) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    mkdir("/spiffs/config", 0775);

    // Not used in current app: audio routed via PWM, skip codec bring-up

    volume_load_apply();

    soundbox_app_t *app = calloc(1, sizeof(soundbox_app_t));
    app->proc_q = xQueueCreate(8, sizeof(void*)); // will be replaced by real type in main
    app->btn_q = xQueueCreate(8, sizeof(void*));
    return (soundbox_app_handle_t)app;
}

esp_err_t soundbox_app_start(esp_periph_set_handle_t set)
{
    if (!set) return ESP_ERR_INVALID_ARG;

    // Ensure SPIFFS mounted
    periph_spiffs_cfg_t spiffs_cfg = {
        .root = "/spiffs",
        .partition_label = NULL,
        .max_files = 5,
        .format_if_mount_failed = true
    };
    esp_periph_handle_t spiffs = periph_spiffs_init(&spiffs_cfg);
    esp_periph_start(set, spiffs);

    // Wait a bit for mount
    vTaskDelay(pdMS_TO_TICKS(100));

    // Not used in current app: audio routed via PWM, skip codec bring-up

    ESP_LOGI(TAG, "Soundbox app subsystems started");
    return ESP_OK;
}

QueueHandle_t soundbox_app_get_queue(soundbox_app_handle_t h)
{
    soundbox_app_t *app = (soundbox_app_t*)h;
    return app->proc_q;
}

void soundbox_app_destroy(soundbox_app_handle_t h)
{
    soundbox_app_t *app = (soundbox_app_t*)h;
    if (!app) return;
    if (app->proc_q) vQueueDelete(app->proc_q);
    if (app->btn_q) vQueueDelete(app->btn_q);
    free(app);
}
