/* Flow table for bridged traffic.
 *
 * Groups packets into bidirectional 5-tuple flows and keeps per-flow volume
 * and timing statistics. This is the unit QoS classification works on: a
 * decision belongs to a conversation, not to an individual packet.
 *
 * Entries come from a statically allocated pool - nothing is malloc'd per
 * flow, so a device running for weeks cannot fragment its heap.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "packet_parser.h"
#include "qos_class.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FLOW_ADDR_LEN       16      /*!< IPv6 sized; IPv4 uses the first 4 bytes */
#define FLOW_TABLE_SIZE     512     /*!< Entries in the pool, a power of two */

/**
 * @brief Identity of a flow.
 *
 * Endpoints are stored in a canonical order, so both directions of one
 * conversation produce the same key.
 */
typedef struct {
    uint8_t addr_a[FLOW_ADDR_LEN];
    uint8_t addr_b[FLOW_ADDR_LEN];
    uint16_t port_a;
    uint16_t port_b;
    uint8_t l3;                 /*!< pkt_l3_proto_t */
    uint8_t ip_proto;
} flow_key_t;

/**
 * @brief Which way round a packet travelled within its flow.
 */
typedef enum {
    FLOW_DIR_A_TO_B = 0,
    FLOW_DIR_B_TO_A,
    FLOW_DIR_MAX
} flow_dir_t;

/**
 * @brief One tracked conversation.
 */
typedef struct {
    flow_key_t key;
    uint64_t packets[FLOW_DIR_MAX];
    uint64_t bytes[FLOW_DIR_MAX];
    int64_t first_us;           /*!< When the flow was first seen */
    int64_t last_us;            /*!< When the last packet arrived */
    uint32_t iat_ewma_us;       /*!< Smoothed inter-arrival time */
    uint32_t rate_bps_ewma;     /*!< Smoothed throughput, both directions */
    uint8_t qos_class;          /*!< qos_class_t, decided once when the flow is created */
} flow_stats_t;

/**
 * @brief Aggregate counters for the table itself.
 */
typedef struct {
    uint32_t active;            /*!< Entries currently in use */
    uint32_t created;           /*!< Flows ever created */
    uint32_t expired;           /*!< Flows removed after going idle */
    uint32_t rejected;          /*!< Packets not tracked because the table was full */
} flow_table_info_t;

/**
 * @brief Start the flow table and its periodic aging and reporting.
 *
 * @return
 *      - ESP_OK on success
 *      - ESP_ERR_INVALID_STATE if already started
 *      - Other error codes from esp_timer
 */
esp_err_t flow_table_start(void);

/**
 * @brief Account one packet against its flow, creating the flow if needed.
 *
 * Frames without an IP header are ignored. ICMP and other portless protocols
 * are tracked with both ports set to zero.
 *
 * Safe to call from different tasks and cores.
 *
 * @param[in] info Parse result for the packet.
 * @param[in] len Frame length in bytes.
 *
 * @return The flow's service class, so the caller can queue the packet
 *         without a second lookup. QOS_CLASS_UNKNOWN for untracked packets.
 */
qos_class_t flow_table_update(const packet_info_t *info, uint32_t len);

/**
 * @brief Read the table's aggregate counters.
 *
 * @param[out] out Receives the counters.
 */
void flow_table_get_info(flow_table_info_t *out);

/**
 * @brief Drop every tracked flow.
 */
void flow_table_reset(void);

#ifdef __cplusplus
}
#endif
