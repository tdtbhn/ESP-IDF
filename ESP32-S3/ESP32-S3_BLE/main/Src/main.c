#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "ble_conn.h"

static const char *TAG = "MAIN";

/* Nhận dữ liệu từ laptop: in ra log và gửi phản hồi (echo) */
static void on_ble_receive(const uint8_t *data, size_t len)
{
    ESP_LOGI(TAG, "Nhận %u byte: %.*s", (unsigned)len, (int)len, (const char *)data);

    char reply[96];
    int n = snprintf(reply, sizeof(reply), "ESP32 da nhan: %.*s",
                     (int)(len > 64 ? 64 : len), (const char *)data);
    ble_conn_send((const uint8_t *)reply, (size_t)(n < (int)sizeof(reply) ? n : (int)sizeof(reply) - 1));
}

static void on_ble_state(bool connected)
{
    ESP_LOGI(TAG, "Laptop %s", connected ? "ĐÃ KẾT NỐI" : "ĐÃ NGẮT KẾT NỐI");
}

void app_main(void)
{
    const ble_conn_config_t cfg = {
        .device_name = "ESP32-S3-BLE",
        .on_receive  = on_ble_receive,
        .on_state    = on_ble_state,
    };
    ESP_ERROR_CHECK(ble_conn_init(&cfg));

    uint32_t counter = 0;
    char msg[48];
    while (1) {
        if (ble_conn_is_ready()) {
            snprintf(msg, sizeof(msg), "Hello laptop #%lu\n", (unsigned long)counter++);
            ble_conn_send_str(msg);
        }
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}
