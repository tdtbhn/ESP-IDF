#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_sleep.h"
#include "driver/gpio.h"
#include "esp_log.h"

#define WAKEUP_GPIO GPIO_NUM_4

static const char *TAG = "LIGHT_SLEEP";

void app_main(void)
{
    // 1. Cấu hình GPIO4 input + pulldown
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << WAKEUP_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,  // giữ mặc định LOW
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&io_conf);

    // 2. Enable GPIO wakeup
    ESP_ERROR_CHECK(esp_sleep_enable_gpio_wakeup());

    // Wake khi GPIO4 = HIGH
    ESP_ERROR_CHECK(gpio_wakeup_enable(WAKEUP_GPIO, GPIO_INTR_HIGH_LEVEL));

    while (1)
    {
        int level = gpio_get_level(WAKEUP_GPIO);

        // 3. CHỐT LỖI: chỉ sleep khi GPIO đang LOW
        if (level == 1)
        {
            ESP_LOGW(TAG, "GPIO4 is HIGH -> cannot sleep, waiting...");
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        esp_light_sleep_start();

        // ===== WAKE UP =====
        esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();

        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}