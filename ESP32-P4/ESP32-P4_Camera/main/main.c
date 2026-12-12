/*
 * ESP32-P4 camera web stream.
 *
 *   Waveshare ESP32-P4-Module-DEV-KIT + Raspberry Pi Camera Module Rev 1.3 (OV5647)
 *
 * The board runs as its own access point: it broadcasts AP_SSID, hands out
 * addresses over DHCP, and serves the stream at http://192.168.4.1/. Connect a
 * phone or laptop straight to that network - no router involved, so nothing has
 * to be on the same LAN.
 *
 * The P4 has no radio of its own; Wi-Fi runs on the ESP32-C6 inside the module
 * and is reached over SDIO by esp_hosted, so the ordinary esp_wifi API works
 * unchanged.
 */

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_event.h"
#include "esp_mac.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "nvs_flash.h"

#include "cam_check.h"
#include "camera.h"
#include "web_server.h"

/* ---- Access point settings ---- */
#define AP_SSID         "ESP32P4-CAM"
#define AP_PASSWORD     "12345678"      /* 8-63 chars, or "" for an open network */
#define AP_CHANNEL      6               /* 1-13, 2.4 GHz */
#define AP_MAX_CLIENTS  4

static const char *TAG = "app";

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base != WIFI_EVENT) {
        return;
    }

    if (id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t *e = (wifi_event_ap_staconnected_t *)data;
        ESP_LOGI(TAG, "client " MACSTR " joined (aid=%d)", MAC2STR(e->mac), e->aid);
    } else if (id == WIFI_EVENT_AP_STADISCONNECTED) {
        wifi_event_ap_stadisconnected_t *e = (wifi_event_ap_stadisconnected_t *)data;
        ESP_LOGI(TAG, "client " MACSTR " left (aid=%d)", MAC2STR(e->mac), e->aid);
    }
}

/* Brings up the soft-AP. The netif's built-in DHCP server starts with it, so a
 * client gets an address as soon as it associates. */
static esp_err_t wifi_start_ap(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                        &wifi_event_handler, NULL, NULL));

    wifi_config_t wifi_cfg = {
        .ap = {
            .ssid = AP_SSID,
            .ssid_len = strlen(AP_SSID),
            .password = AP_PASSWORD,
            .channel = AP_CHANNEL,
            .max_connection = AP_MAX_CLIENTS,
            /* A password shorter than 8 characters cannot be WPA2, so an empty
             * one means the network is open. */
            .authmode = (strlen(AP_PASSWORD) >= 8) ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN,
            .pmf_cfg = { .required = false },
        },
    };

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    /* Streaming is bursty; keeping the radio awake avoids stutter. */
    esp_wifi_set_ps(WIFI_PS_NONE);

    ESP_LOGI(TAG, "soft-AP \"%s\" up on channel %d (%s)", AP_SSID, AP_CHANNEL,
             strlen(AP_PASSWORD) >= 8 ? "WPA2" : "open");
    return ESP_OK;
}

void app_main(void)
{
    ESP_LOGI(TAG, "ESP32-P4 camera web stream (AP mode)");

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    /* Prove the camera is physically there before touching the video pipeline,
     * so a cabling fault reads as a cabling fault. */
    i2c_master_bus_handle_t sccb_bus = cam_check_sccb();
    if (!sccb_bus) {
        ESP_LOGE(TAG, "camera not detected, stopping here");
        return;
    }

    if (camera_init(sccb_bus) != ESP_OK) {
        ESP_LOGE(TAG, "camera bring-up failed");
        ESP_LOGE(TAG, "SCCB works but the pipeline does not - suspect the four MIPI");
        ESP_LOGE(TAG, "differential pairs: cable quality, a partly seated connector,");
        ESP_LOGE(TAG, "or a lane/clock swap in the adapter");
        return;
    }

    if (wifi_start_ap() != ESP_OK) {
        return;
    }

    if (web_server_start() != ESP_OK) {
        return;
    }

    esp_netif_ip_info_t ip;
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    if (netif && esp_netif_get_ip_info(netif, &ip) == ESP_OK) {
        uint32_t w = 0, h = 0;
        camera_get_size(&w, &h);
        ESP_LOGI(TAG, "-------------------------------------------------");
        ESP_LOGI(TAG, " join Wi-Fi : %s / %s", AP_SSID,
                 strlen(AP_PASSWORD) ? AP_PASSWORD : "<open>");
        ESP_LOGI(TAG, " live view  : http://" IPSTR "/", IP2STR(&ip.ip));
        ESP_LOGI(TAG, " raw MJPEG  : http://" IPSTR "/stream", IP2STR(&ip.ip));
        ESP_LOGI(TAG, " snapshot   : http://" IPSTR "/jpg", IP2STR(&ip.ip));
        ESP_LOGI(TAG, " resolution : %lux%lu", (unsigned long)w, (unsigned long)h);
        ESP_LOGI(TAG, "-------------------------------------------------");
    }
}
