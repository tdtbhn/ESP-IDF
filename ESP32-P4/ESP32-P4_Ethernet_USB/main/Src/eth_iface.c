#include <stdint.h>
#include "esp_eth.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_check.h"
#include "eth_iface.h"

// Waveshare ESP32-P4-Module-DEV-KIT: onboard IP101GRI Ethernet PHY on RMII.
// RMII data/clock GPIOs already match ESP-IDF's ESP32-P4 EMAC defaults
// (MDC=31 MDIO=52 REF_CLK=50(ext in) TX_EN=49 TXD0=34 TXD1=35 CRS_DV=28
// RXD0=29 RXD1=30), so only the PHY address and reset pin need setting.
#define ETH_PHY_ADDR        1
#define ETH_PHY_RST_GPIO    51

static const char *TAG = "eth_iface";

static esp_eth_handle_t s_eth_handle = NULL;
static bool s_link_up = false;
static eth_iface_rx_cb_t s_rx_cb = NULL;
static void *s_rx_ctx = NULL;

/* Ethernet driver's raw input path, registered in place of the TCP/IP stack. */
static esp_err_t eth_stack_input(esp_eth_handle_t eth_handle, uint8_t *buffer, uint32_t len, void *priv)
{
    return s_rx_cb(buffer, len, s_rx_ctx);
}

static void eth_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    uint8_t mac_addr[6] = {0};
    esp_eth_handle_t eth_handle = *(esp_eth_handle_t *)event_data;

    switch (event_id) {
    case ETHERNET_EVENT_CONNECTED:
        s_link_up = true;
        esp_eth_ioctl(eth_handle, ETH_CMD_G_MAC_ADDR, mac_addr);
        ESP_LOGI(TAG, "Link Up, HW Addr %02x:%02x:%02x:%02x:%02x:%02x",
                 mac_addr[0], mac_addr[1], mac_addr[2], mac_addr[3], mac_addr[4], mac_addr[5]);
        break;
    case ETHERNET_EVENT_DISCONNECTED:
        s_link_up = false;
        ESP_LOGI(TAG, "Link Down");
        break;
    case ETHERNET_EVENT_START:
        ESP_LOGI(TAG, "Started");
        break;
    case ETHERNET_EVENT_STOP:
        s_link_up = false;
        ESP_LOGI(TAG, "Stopped");
        break;
    default:
        break;
    }
}

static esp_err_t eth_driver_install(esp_eth_handle_t *eth_handle_out)
{
    eth_mac_config_t mac_config = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_config = ETH_PHY_DEFAULT_CONFIG();
    phy_config.phy_addr = ETH_PHY_ADDR;
    phy_config.reset_gpio_num = ETH_PHY_RST_GPIO;

    // Default ESP32-P4 EMAC pin mapping already matches this board's PHY wiring.
    eth_esp32_emac_config_t esp32_emac_config = ETH_ESP32_EMAC_DEFAULT_CONFIG();

    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&esp32_emac_config, &mac_config);
    ESP_RETURN_ON_FALSE(mac != NULL, ESP_FAIL, TAG, "create MAC instance failed");

    esp_eth_phy_t *phy = esp_eth_phy_new_ip101(&phy_config);
    if (phy == NULL) {
        ESP_LOGE(TAG, "create PHY instance failed");
        mac->del(mac);
        return ESP_FAIL;
    }

    esp_eth_config_t config = ETH_DEFAULT_CONFIG(mac, phy);
    esp_err_t err = esp_eth_driver_install(&config, eth_handle_out);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "driver install failed: %s", esp_err_to_name(err));
        mac->del(mac);
        phy->del(phy);
        return err;
    }

    return ESP_OK;
}

esp_err_t eth_iface_start(eth_iface_rx_cb_t rx_cb, void *ctx)
{
    ESP_RETURN_ON_FALSE(rx_cb != NULL, ESP_ERR_INVALID_ARG, TAG, "rx_cb cannot be NULL");
    ESP_RETURN_ON_FALSE(s_eth_handle == NULL, ESP_ERR_INVALID_STATE, TAG, "already started");

    s_rx_cb = rx_cb;
    s_rx_ctx = ctx;

    ESP_RETURN_ON_ERROR(eth_driver_install(&s_eth_handle), TAG, "init failed");

    // Deliver frames to our callback instead of the (unused) TCP/IP stack, and
    // accept frames not addressed to our own MAC so traffic for hosts behind
    // the bridge is picked up too.
    ESP_RETURN_ON_ERROR(esp_eth_update_input_path(s_eth_handle, eth_stack_input, NULL), TAG, "input path failed");
    bool promiscuous = true;
    ESP_RETURN_ON_ERROR(esp_eth_ioctl(s_eth_handle, ETH_CMD_S_PROMISCUOUS, &promiscuous), TAG, "promiscuous failed");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, &eth_event_handler, NULL), TAG, "handler failed");
    ESP_RETURN_ON_ERROR(esp_eth_start(s_eth_handle), TAG, "start failed");

    return ESP_OK;
}

esp_err_t eth_iface_send(void *buffer, uint16_t len)
{
    if (!s_link_up) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_eth_transmit(s_eth_handle, buffer, len);
}

bool eth_iface_is_link_up(void)
{
    return s_link_up;
}

esp_err_t eth_iface_get_mac(uint8_t mac_addr[6])
{
    ESP_RETURN_ON_FALSE(mac_addr != NULL, ESP_ERR_INVALID_ARG, TAG, "mac_addr cannot be NULL");
    ESP_RETURN_ON_FALSE(s_eth_handle != NULL, ESP_ERR_INVALID_STATE, TAG, "not started");
    return esp_eth_ioctl(s_eth_handle, ETH_CMD_G_MAC_ADDR, mac_addr);
}
