/* Traffic counters for the bridge.
 *
 * Records every frame crossing the bridge and periodically reports totals and
 * throughput. Classification stops at the protocol level (ARP / IPv4 / IPv6,
 * then TCP / UDP / ICMP) - enough to see the shape of the traffic without
 * parsing addresses, ports or payload yet.
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Direction a frame travelled through the bridge.
 */
typedef enum {
    PKT_DIR_RX = 0,     /*!< Received from the RJ45 port */
    PKT_DIR_TX,         /*!< Sent out of the RJ45 port, i.e. from the USB host */
    PKT_DIR_MAX
} pkt_dir_t;

/**
 * @brief Cumulative counters for one direction.
 */
typedef struct {
    uint64_t packets;   /*!< Frames counted */
    uint64_t bytes;     /*!< Bytes counted, including the Ethernet header */
    uint32_t arp;       /*!< Frames carrying ARP */
    uint32_t ipv4;      /*!< Frames carrying IPv4 */
    uint32_t ipv6;      /*!< Frames carrying IPv6 */
    uint32_t tcp;       /*!< IPv4/IPv6 frames carrying TCP */
    uint32_t udp;       /*!< IPv4/IPv6 frames carrying UDP */
    uint32_t icmp;      /*!< IPv4/IPv6 frames carrying ICMP or ICMPv6 */
    uint32_t other;     /*!< Anything not classified above, and runt frames */
} packet_stats_t;

/**
 * @brief Start periodic reporting of the counters.
 *
 * @return
 *      - ESP_OK on success
 *      - ESP_ERR_INVALID_STATE if already started
 *      - Other error codes from esp_timer
 */
esp_err_t packet_monitor_start(void);

/**
 * @brief Record one frame.
 *
 * Safe to call concurrently from different tasks and cores. Cheap enough for
 * the forwarding path: a bounded header inspection under a short spinlock.
 *
 * @param[in] dir Which way the frame went.
 * @param[in] frame Frame, starting at the Ethernet header.
 * @param[in] len Frame length in bytes.
 */
void packet_monitor_record(pkt_dir_t dir, const uint8_t *frame, uint32_t len);

/**
 * @brief Read a consistent snapshot of one direction's counters.
 *
 * @param[in] dir Direction to read.
 * @param[out] out Receives the counters.
 */
void packet_monitor_get(pkt_dir_t dir, packet_stats_t *out);

/**
 * @brief Zero all counters.
 */
void packet_monitor_reset(void);

#ifdef __cplusplus
}
#endif
