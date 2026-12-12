#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp32-dht11.h"

static const char *TAG = "APP";

void app_main(void)
{
    dht11_t dht = {
        .dht11_pin = GPIO_NUM_3,
        .temperature = 0.0f,
        .humidity = 0.0f};

    while (1)
    {
        int rc = dht11_read(&dht, 5);
        if (rc == 0)
        {
            ESP_LOGI(TAG, "Temp: %.1f C, Humi: %.1f %%", dht.temperature, dht.humidity);
        }
        else
        {
            ESP_LOGW(TAG, "DHT11 read failed (timeout)");
        }
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}