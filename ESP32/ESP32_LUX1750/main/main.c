
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "bh1750.h"

static const char *TAG = "app_main";

static void bh1750_task(void *pv)
{
    Bh1750_Init();

    while (1)
    {
        float lux = Bh1750_Read();
        if (lux < 0)
        {
            ESP_LOGE(TAG, "BH1750 read failed");
        }
        else
        {
            ESP_LOGI(TAG, "Ambient light: %.2f lx", lux);
        }
        // Đợi 1s trước lần đọc tiếp theo. Đảm bảo lớn hơn thời gian đo của chế độ đã chọn.
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    vTaskDelete(NULL);
}

void app_main(void)
{
    xTaskCreate(bh1750_task, "bh1750_task", 4 * 1024, NULL, 5, NULL);
}
