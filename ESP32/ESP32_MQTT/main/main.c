#include "my_wifi.h"
#include "my_mqtt.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TAG_MAIN "[MAIN]"

void app_main(void)
{
    wifi_init_sta("thang", "11122004");

    my_mqtt_init_t mqtt_cfg = {
        .server = "mqtt://broker.emqx.io", // Server broker
        .topic_pub = "smart_scale/pub",    // topic publish
        .topic_sub = "smart_scale/app"     // topic subscribe
    };

    ESP_LOGI(TAG_MAIN, "Initializing MQTT...");
    my_mqtt_init(&mqtt_cfg);

    while (1)
    {
        my_mqtt_pub(mqtt_cfg.topic_pub, "{\"msg\":\"Hello from ESP32\"}");

        my_mqtt_message_t msg;
        if (my_mqtt_getmess(&msg))
        {
            ESP_LOGI(TAG_MAIN, "Received -> topic: %s | payload: %s", msg.topic, msg.payload);
        }

        vTaskDelay(pdMS_TO_TICKS(3000));
    }
}
