#include <stdio.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

void app_main(void)
{
    while(1)
    {
        ESP_LOGI("APP_MAIN", "Hello, ESP32!");
        vTaskDelay(pdMS_TO_TICKS(1000)); // Delay for 1 second
    }

}
