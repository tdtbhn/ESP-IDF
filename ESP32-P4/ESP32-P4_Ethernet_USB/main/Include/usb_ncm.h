/* USB CDC-NCM network device (Ethernet-over-USB).
 *
 * Presents the board to a USB host as a network adapter and exchanges raw
 * Ethernet frames with it, so the host's traffic can be bridged to another
 * L2 interface.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Called for every frame received from the USB host.
 *
 * Runs in the TinyUSB task context.
 *
 * @note Does not take ownership of @p buffer: it belongs to TinyUSB and is
 *       only valid until the callback returns. Copy it if you need it later.
 *
 * @param[in] buffer Frame payload.
 * @param[in] len Frame length in bytes.
 * @param[in] ctx User context given to usb_ncm_start().
 */
typedef esp_err_t (*usb_ncm_rx_cb_t)(void *buffer, uint16_t len, void *ctx);

/**
 * @brief Install the USB stack and start the NCM network device.
 *
 * Enumerates on the high-speed USB-OTG port. Succeeds regardless of whether a
 * host is attached; frames are simply dropped until one is.
 *
 * @param[in] rx_cb Receive callback. Must not be NULL.
 * @param[in] ctx User context passed to @p rx_cb.
 *
 * @return
 *      - ESP_OK on success
 *      - ESP_ERR_INVALID_ARG if @p rx_cb is NULL
 *      - ESP_ERR_INVALID_STATE if already started
 *      - Other error codes from the TinyUSB driver
 */
esp_err_t usb_ncm_start(usb_ncm_rx_cb_t rx_cb, void *ctx);

/**
 * @brief Queue a frame for transmission to the USB host.
 *
 * Returns as soon as the frame is queued rather than waiting for the transfer
 * to complete, so the caller is never blocked by USB latency.
 *
 * @note Takes ownership of @p buffer, which must have been allocated with
 *       malloc(). It is freed once the transfer completes, and also on every
 *       failure path, so the caller must not free or reuse it.
 *
 * @param[in] buffer Frame payload.
 * @param[in] len Frame length in bytes.
 *
 * @return
 *      - ESP_OK if the frame was queued
 *      - ESP_ERR_INVALID_STATE if no host is attached
 *      - ESP_ERR_NO_MEM if the frame could not be queued
 */
esp_err_t usb_ncm_send(void *buffer, uint16_t len);

/**
 * @brief Whether another packet can be handed over right now.
 *
 * Each queued packet occupies a slot in TinyUSB's fixed-size device event
 * queue until the stack has copied it out. Submitting past that point makes
 * the stack drop events, which strands the packet and leaks its buffer, so a
 * producer must stop rather than push through.
 *
 * @param[in] reserve Slots to leave free for other producers. Pass 0 to use
 *                    the full capacity. A producer of traffic that can afford
 *                    to wait passes a non-zero value, so that capacity is
 *                    still there for one that cannot - otherwise every
 *                    producer stalls at the same moment and the ability to
 *                    prioritise between them is lost exactly when it matters.
 *
 * @return true if usb_ncm_send() has room to accept a packet.
 */
bool usb_ncm_can_send(uint8_t reserve);

#ifdef __cplusplus
}
#endif
