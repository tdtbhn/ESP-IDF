#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_mac.h"

#include "dev_info.h"
#include "app_device.h"

static const char *TAG = "APP_DEVICE";

static char s_sn[32] = {0};
static char s_imei[32] = {0};

void get_mac_sn_imei(char sn_out[32], char imei_out[32])
{
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(sn_out, 32, _get_device_sn());
    ESP_LOGW(TAG, "sn out = %s", sn_out);
    snprintf(imei_out, 32, "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

void app_device_init(void)
{
    get_mac_sn_imei(s_sn, s_imei);
}

char *app_device_sn(void)
{
    return s_sn;
}

char *app_device_imei(void)
{
    return s_imei;
}
