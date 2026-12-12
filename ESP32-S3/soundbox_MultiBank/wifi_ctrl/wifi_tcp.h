#ifndef WIFI_TCP_H
#define WIFI_TCP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_wifi_setting.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Temporary test identity. Set to "" to use the SN stored in NVS. */
#ifndef WIFI_TCP_TEST_DEVICE_SN
#define WIFI_TCP_TEST_DEVICE_SN "7010D131F000011"
#endif

/* App provisioning protocol, matching customer_vnpt_tcp_client.c. */
#ifndef WIFI_TCP_PROVISION_APP_HOST
#define WIFI_TCP_PROVISION_APP_HOST "192.168.10.2"
#endif

#ifndef WIFI_TCP_PROVISION_APP_PORT
#define WIFI_TCP_PROVISION_APP_PORT 8080
#endif

#ifndef WIFI_TCP_PROVISION_HELLO
#define WIFI_TCP_PROVISION_HELLO "{\"SSID\":\"\"}"
#endif

/*
 * Test mode: start SoftAP + TCP provisioning immediately after boot.
 * Default off so normal boot waits for the VOLUP long-press trigger;
 * override to 1 from the build configuration to re-enable for testing.
 */
#ifndef WIFI_TCP_BOOT_PROVISIONING
#define WIFI_TCP_BOOT_PROVISIONING 0
#endif

#define WIFI_TCP_WAIT_FOREVER UINT32_MAX

typedef esp_err_t (*wifi_tcp_credentials_cb_t)(const wifi_config_t *wifi_cfg,
                                                void *ctx);

typedef struct {
    const char *ap_ssid;
    const char *ap_password;
    int ap_channel;
    const char *app_host;
    uint16_t app_port;
    wifi_tcp_credentials_cb_t credentials_cb;
    void *credentials_ctx;
} wifi_tcp_provisioning_info_t;

#define WIFI_TCP_PROVISIONING_INFO_DEFAULT() { \
    .ap_ssid = "Tingpay", \
    .ap_password = NULL, \
    .ap_channel = 6, \
    .app_host = WIFI_TCP_PROVISION_APP_HOST, \
    .app_port = WIFI_TCP_PROVISION_APP_PORT, \
    .credentials_cb = NULL, \
    .credentials_ctx = NULL, \
}

/**
 * Create an ADF Wi-Fi setting which provisions through the phone app's TCP
 * server. The device keeps SoftAP active while waiting for JSON SSID/PASS.
 */
esp_wifi_setting_handle_t wifi_tcp_provisioning_create(
    const wifi_tcp_provisioning_info_t *info);

/**
 * Stop SoftAP, wait for the radio to settle, then submit credentials to the
 * ADF Wi-Fi service so it can connect in STA mode.
 */
esp_err_t wifi_tcp_provisioning_apply_credentials(
    esp_wifi_setting_handle_t setting,
    const wifi_config_t *wifi_cfg);

/**
 * Start the complete Wi-Fi service in its own task.
 *
 * This function owns the ADF wifi_service handle, the TCP provisioning handle,
 * the event queue and the provisioning controller task. device_sn is copied,
 * so the caller does not have to keep the input buffer alive.
 */
esp_err_t wifi_tcp_start_task(const char *device_sn);

/** Queue a request to enter or leave TCP provisioning mode. */
esp_err_t wifi_tcp_start_provisioning(void);
esp_err_t wifi_tcp_stop_provisioning(void);

/** Ghep noi that bai: ngat han STA va huy moi vong retry am tham. Radio chi
 *  hoat dong lai khi nguoi dung bam giu (+) de vao mode pair. */
esp_err_t wifi_tcp_abort_connection(void);

/** Read-only module status helpers for the rest of the application. */
bool wifi_tcp_is_ready(void);
bool wifi_tcp_is_provisioning(void);
bool wifi_tcp_is_connected(void);

/**
 * Wait until STA has an IP address.
 *
 * @param timeout_ms timeout in milliseconds, or WIFI_TCP_WAIT_FOREVER.
 * @return true when connected, false on timeout or before module start.
 */
bool wifi_tcp_wait_connected(uint32_t timeout_ms);

/**
 * Get the RSSI of the currently connected AP.
 *
 * @param[out] rssi receives the RSSI in dBm on success.
 * @return ESP_OK on success, or the error from esp_wifi_sta_get_ap_info
 *         (e.g. ESP_ERR_WIFI_NOT_CONNECT when STA is not connected).
 */
esp_err_t wifi_tcp_get_rssi(int8_t *rssi);

#ifdef __cplusplus
}
#endif

#endif /* WIFI_TCP_H */
