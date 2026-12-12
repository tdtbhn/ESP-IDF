/* ota_handler.c - Authenticated HTTPS firmware OTA using esp_https_ota.
 *
 * Flow (esp_https_ota advanced API):
 *   esp_https_ota_begin()        connect + open passive OTA app partition
 *   esp_https_ota_get_img_desc() read remote esp_app_desc_t (version check)
 *   esp_https_ota_perform() loop stream + write flash chunk by chunk
 *   esp_https_ota_finish()       validate image + set boot partition
 *   esp_restart()                boot into the new slot
 *
 * Security headers (same scheme as http_download.c voice downloads) are
 * attached through http_client_init_cb, which esp_https_ota invokes right
 * after creating its internal esp_http_client and before the request opens.
 */
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_ota_ops.h"
#include "esp_https_ota.h"
#include "esp_http_client.h"
#include "esp_wifi.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_device.h"
#include "http_download.h"
#include "led_task.h"
#include "audio_PlayMP3.h"
#include "wifi_tcp.h"
#include "mqtt_ctrl.h"

#include "ota_handler.h"

extern esp_err_t esp_crt_bundle_attach(void *conf);

static const char *TAG = "OTA_HANDLER";

#define OTA_TASK_STACK       (8 * 1024)
#define OTA_TASK_PRIO        5
#define OTA_PROGRESS_STEP    (64 * 1024)
#define OTA_REBOOT_DELAY_MS  2000
#define OTA_DOWNLOAD_BUDGET_MS  (7 * 60 * 1000)
#define OTA_TOTAL_BUDGET_MS     (10 * 60 * 1000)

typedef struct {
    char url[512];
    char header_uid[64];
    char header_apikey[256];
    int timeout_ms;
} ota_handler_ctx_t;

/* Single OTA at a time: the ctx must be static because http_client_init_cb
 * has no user-data argument, so the callback reads the headers from here. */
static ota_handler_ctx_t s_ctx;
static volatile bool s_ota_running = false;
static OTA_Https_ResultCb s_result_cb = NULL;

void OTA_Https_SetResultCallback(OTA_Https_ResultCb cb)
{
    s_result_cb = cb;
}

bool OTA_Https_IsRunning(void)
{
    return s_ota_running;
}

static esp_err_t ota_http_client_init_cb(esp_http_client_handle_t client)
{
    esp_http_client_set_header(client, "uid", s_ctx.header_uid);
    esp_http_client_set_header(client, "apikey", s_ctx.header_apikey);
    esp_http_client_set_header(client, "User-Agent", HTTP_USER_AGENT);
    return ESP_OK;
}

static void ota_handler_task(void *arg)
{
    (void)arg;
    bool flashed = false;
    bool skip_same_version = false;
    esp_https_ota_handle_t ota_handle = NULL;
    esp_err_t err = ESP_FAIL;
    esp_app_desc_t new_app = {0};

    int64_t task_start_us = esp_timer_get_time();
    int64_t download_us = 0; /* tong thoi gian cong don trong esp_https_ota_perform() */
    int total_image_size = 0;

    led_task_post(LED_EVT_OTA_BEGIN);
    ESP_LOGI(TAG, "OTA start: %s (timeout=%d ms)", s_ctx.url, s_ctx.timeout_ms);

    mqtt_ctrl_cancel_delayed_start();
    my_mqtt_end();
    esp_err_t ps_err = esp_wifi_set_ps(WIFI_PS_NONE);
    if (ps_err != ESP_OK) {
        ESP_LOGW(TAG, "failed to disable wifi power save for OTA: %s", esp_err_to_name(ps_err));
    }
    PlayMP3File(NO26);

    TickType_t overall_start = xTaskGetTickCount();
    TickType_t dl_start = overall_start;
    for (;;) {
        esp_http_client_config_t http_cfg = {
            .url = s_ctx.url,
            .timeout_ms = s_ctx.timeout_ms,
            .skip_cert_common_name_check = true,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .keep_alive_enable = true,
            .buffer_size = 4096,
        };
        esp_https_ota_config_t ota_cfg = {
            .http_config = &http_cfg,
            .http_client_init_cb = ota_http_client_init_cb,
        };

        err = esp_https_ota_begin(&ota_cfg, &ota_handle);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_https_ota_begin failed: %s", esp_err_to_name(err));
        } else {
            err = esp_https_ota_get_img_desc(ota_handle, &new_app);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "failed to read remote image header: %s", esp_err_to_name(err));
            }
        }

        if (err == ESP_OK) {
            esp_app_desc_t running_app = {0};
            const esp_partition_t *running_part = esp_ota_get_running_partition();
            if (running_part &&
                esp_ota_get_partition_description(running_part, &running_app) == ESP_OK) {
                ESP_LOGI(TAG, "running=%s '%s', remote=%s '%s'",
                         running_app.version, running_app.project_name,
                         new_app.version, new_app.project_name);
#if OTA_HANDLER_SKIP_SAME_VERSION
                if (strncmp(running_app.version, new_app.version, sizeof(new_app.version)) == 0) {
                    ESP_LOGW(TAG, "remote version equals running version, skipping OTA");
                    err = ESP_ERR_INVALID_VERSION;
                    skip_same_version = true;
                }
#endif
            }
        }

        if (err == ESP_OK) {
            int total = esp_https_ota_get_image_size(ota_handle);
            total_image_size = total;
            int last_logged = 0;
            int64_t attempt_start_us = esp_timer_get_time();
            while (1) {
                err = esp_https_ota_perform(ota_handle);
                if (err != ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
                    break;
                }
                int read_len = esp_https_ota_get_image_len_read(ota_handle);
                if (read_len - last_logged >= OTA_PROGRESS_STEP) {
                    last_logged = read_len;
                    ESP_LOGI(TAG, "OTA progress: %d/%d bytes", read_len, total);
                }
            }
            download_us += esp_timer_get_time() - attempt_start_us;
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "esp_https_ota_perform failed: %s", esp_err_to_name(err));
            } else if (!esp_https_ota_is_complete_data_received(ota_handle)) {
                ESP_LOGE(TAG, "incomplete image received, aborting");
                err = ESP_ERR_INVALID_SIZE;
            }
        }

        if (err == ESP_OK) {
            break; /* Tai xong -> thoat retry loop, sang buoc finish()/flash */
        }

        if (ota_handle) {
            esp_https_ota_abort(ota_handle);
            ota_handle = NULL;
        }

        if (skip_same_version) {
            break; /* Khong phai loi mang - khong retry */
        }

        uint32_t elapsed_dl_ms = (uint32_t)((xTaskGetTickCount() - dl_start) * portTICK_PERIOD_MS);
        uint32_t elapsed_total_ms = (uint32_t)((xTaskGetTickCount() - overall_start) * portTICK_PERIOD_MS);
        if (elapsed_dl_ms >= OTA_DOWNLOAD_BUDGET_MS || elapsed_total_ms >= OTA_TOTAL_BUDGET_MS) {
            ESP_LOGE(TAG, "OTA download exceeded budget (dl=%u/%u ms, total=%u/%u ms), giving up",
                     (unsigned)elapsed_dl_ms, (unsigned)OTA_DOWNLOAD_BUDGET_MS,
                     (unsigned)elapsed_total_ms, (unsigned)OTA_TOTAL_BUDGET_MS);
            break;
        }

        uint32_t budget_left_ms = OTA_DOWNLOAD_BUDGET_MS - elapsed_dl_ms;
        uint32_t total_left_ms = OTA_TOTAL_BUDGET_MS - elapsed_total_ms;
        if (total_left_ms < budget_left_ms) {
            budget_left_ms = total_left_ms;
        }
        ESP_LOGW(TAG, "OTA download error (%s), waiting for network to retry (%u ms left)",
                 esp_err_to_name(err), (unsigned)budget_left_ms);
        (void)wifi_tcp_wait_connected(budget_left_ms);
    }

    if (err == ESP_OK) {
        err = esp_https_ota_finish(ota_handle);
        ota_handle = NULL; /* finish() releases the handle in every case */
        if (err != ESP_OK) {
            if (err == ESP_ERR_OTA_VALIDATE_FAILED) {
                ESP_LOGE(TAG, "image validation failed (corrupted image)");
            } else {
                ESP_LOGE(TAG, "esp_https_ota_finish failed: %s", esp_err_to_name(err));
            }
        } else {
            flashed = true;
            uint32_t download_ms = (uint32_t)(download_us / 1000);
            uint32_t kbps = download_ms ? (uint32_t)(((int64_t)total_image_size * 1000) / download_ms / 1024) : 0;
            ESP_LOGI(TAG, "OTA download: %d bytes in %u ms (~%u KB/s)",
                     total_image_size, (unsigned)download_ms, (unsigned)kbps);
            ESP_LOGI(TAG, "OTA success (version %s), rebooting in %d ms",
                     new_app.version, OTA_REBOOT_DELAY_MS);
        }
    }

    if (ota_handle) {
        esp_https_ota_abort(ota_handle);
    }

    /* Let the agent persist the pending platform response before the
     * restart wipes RAM state (the marker file is what survives). */
    if (s_result_cb) {
        s_result_cb(flashed, flashed ? ESP_OK : err);
    }

    ESP_LOGI(TAG, "OTA total elapsed: %u ms (flashed=%d)",
             (unsigned)((esp_timer_get_time() - task_start_us) / 1000), flashed);

    /* Both outcomes announce the result then reboot; the OTA LED pattern
     * is kept until the restart. PlayMP3File blocks until playback ends. */
    if (flashed) {
        PlayMP3File(NO27); /* cap nhat thanh cong, dang khoi dong lai */
    } 
    
    else {
        ESP_LOGE(TAG, "OTA failed (%s), rebooting", esp_err_to_name(err));
        PlayMP3File(NO28); /* cap nhat that bai, dang khoi dong lai */
    }

    vTaskDelay(pdMS_TO_TICKS(OTA_REBOOT_DELAY_MS));
    s_ota_running = false;
    esp_restart();
}

esp_err_t OTA_Https_Start(const char *url, const char *file_name, int timeout_ms)
{
    if (!url || url[0] == '\0') {
        ESP_LOGE(TAG, "invalid OTA URL");
        return ESP_ERR_INVALID_ARG;
    }

    if (s_ota_running) {
        ESP_LOGW(TAG, "OTA already in progress, ignoring request");
        return ESP_ERR_INVALID_STATE;
    }

    const char *sn_device = app_device_sn();
    if (!sn_device || sn_device[0] == '\0') {
        ESP_LOGE(TAG, "device SN not available");
        return ESP_ERR_INVALID_ARG;
    }

    /* Join url + file_name, inserting exactly one '/' between them */
    char full_url[sizeof(s_ctx.url)];
    int url_len;
    if (file_name && file_name[0] != '\0') {
        size_t base_len = strlen(url);
        bool base_slash = (base_len > 0 && url[base_len - 1] == '/');
        bool name_slash = (file_name[0] == '/');
        const char *sep = (base_slash || name_slash) ? "" : "/";
        const char *name = (base_slash && name_slash) ? file_name + 1 : file_name;
        url_len = snprintf(full_url, sizeof(full_url), "%s%s%s", url, sep, name);
    } else {
        url_len = snprintf(full_url, sizeof(full_url), "%s", url);
    }
    if (url_len <= 0 || url_len >= (int)sizeof(full_url)) {
        ESP_LOGE(TAG, "OTA URL too long");
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t *secret_key = crt_seretkey_from_uid(sn_device);
    if (!secret_key) {
        ESP_LOGE(TAG, "failed to derive secret key from SN");
        return ESP_ERR_NO_MEM;
    }
    char *api_key_b64 = crt_APIKey(sn_device, secret_key);
    free(secret_key);
    if (!api_key_b64) {
        ESP_LOGE(TAG, "failed to create API key");
        return ESP_ERR_NO_MEM;
    }

    memset(&s_ctx, 0, sizeof(s_ctx));
    strncpy(s_ctx.url, full_url, sizeof(s_ctx.url) - 1);
    strncpy(s_ctx.header_uid, sn_device, sizeof(s_ctx.header_uid) - 1);
    strncpy(s_ctx.header_apikey, api_key_b64, sizeof(s_ctx.header_apikey) - 1);
    s_ctx.timeout_ms = (timeout_ms > 0) ? timeout_ms : OTA_HANDLER_DEFAULT_TIMEOUT_MS;
    free(api_key_b64);

    s_ota_running = true;
    if (xTaskCreate(ota_handler_task, "ota_https", OTA_TASK_STACK,
                    NULL, OTA_TASK_PRIO, NULL) != pdPASS) {
        s_ota_running = false;
        ESP_LOGE(TAG, "failed to create OTA task");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "queued authenticated OTA: %s", s_ctx.url);
    return ESP_OK;
}
