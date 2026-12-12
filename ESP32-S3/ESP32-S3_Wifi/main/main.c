#include "my_wifi.h"

#define SSID "P.407"
#define PASSWORD "12345678"

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    wifi_init_sta(SSID, PASSWORD);
}
