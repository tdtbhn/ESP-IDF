/* Raw L2 Ethernet interface for the onboard RJ45 port.
 *
 * Drives the ESP32-P4 EMAC + IP101GRI PHY without esp-netif or lwIP: received
 * frames are handed straight to a callback and outgoing frames are written
 * straight to the MAC, so the port can be bridged to another L2 interface.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Called for every frame received on the RJ45 port.
 *
 * Runs in the Ethernet driver's RX task context.
 *
 * @note Takes ownership of @p buffer, which was allocated with malloc().
 *       The callback must free it, or pass it to something that will.
 *
 * @param[in] buffer Frame payload.
 * @param[in] len Frame length in bytes.
 * @param[in] ctx User context given to eth_iface_start().
 */
typedef esp_err_t (*eth_iface_rx_cb_t)(uint8_t *buffer, uint32_t len, void *ctx);

/**
 * @brief Initialize and start the Ethernet port in raw L2 mode.
 *
 * Installs the MAC/PHY drivers, routes received frames to @p rx_cb, and puts
 * the MAC in promiscuous mode so it also accepts frames addressed to other
 * hosts (required when bridging traffic for a device behind another port).
 *
 * @note Requires a default event loop to already exist.
 *
 * @param[in] rx_cb Receive callback. Must not be NULL.
 * @param[in] ctx User context passed to @p rx_cb.
 *
 * @return
 *      - ESP_OK on success
 *      - ESP_ERR_INVALID_ARG if @p rx_cb is NULL
 *      - ESP_ERR_INVALID_STATE if already started
 *      - Other error codes from the Ethernet driver
 */
esp_err_t eth_iface_start(eth_iface_rx_cb_t rx_cb, void *ctx);

/**
 * @brief Transmit a frame on the RJ45 port.
 *
 * @note Does not take ownership of @p buffer: the MAC copies it into its DMA
 *       descriptors before returning, so the caller may reuse or free it.
 *
 * @param[in] buffer Frame payload.
 * @param[in] len Frame length in bytes.
 *
 * @return
 *      - ESP_OK if the frame was handed to the MAC
 *      - ESP_ERR_INVALID_STATE if the port is not started or the link is down
 *      - Other error codes from the Ethernet driver
 */
esp_err_t eth_iface_send(void *buffer, uint16_t len);

/**
 * @brief Whether the Ethernet link is currently up.
 */
bool eth_iface_is_link_up(void);

/**
 * @brief Read the port's hardware MAC address.
 *
 * @param[out] mac_addr Six-byte buffer receiving the address.
 *
 * @return
 *      - ESP_OK on success
 *      - ESP_ERR_INVALID_ARG if @p mac_addr is NULL
 *      - ESP_ERR_INVALID_STATE if the port is not started
 */
esp_err_t eth_iface_get_mac(uint8_t mac_addr[6]);

#ifdef __cplusplus
}
#endif
