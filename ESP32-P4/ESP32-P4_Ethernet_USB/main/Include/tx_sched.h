/* Transmit scheduler: two class queues drained by deficit round robin.
 *
 * Producers hand packets over and return immediately; a dedicated task
 * decides the order they actually go out in. Without this separation there
 * is no queue to reorder - a packet forwarded straight from the receive
 * callback has already left before any scheduling decision could apply.
 *
 * Queues are deliberately shallow. Deep buffers would smooth throughput but
 * add standing delay, which is the opposite of what the high queue exists
 * for.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "qos_class.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Sends one packet onward, taking ownership of the buffer.
 *
 * Must free the buffer on every path, success or failure - the scheduler
 * hands the packet over completely and never touches it again.
 */
typedef esp_err_t (*tx_sched_send_fn)(void *buffer, uint16_t len);

/**
 * @brief Reports whether the send path can accept another packet.
 *
 * Lets the scheduler hold packets in its own queues instead of pushing them
 * into a saturated downstream - which is also what gives the queues something
 * to prioritise between.
 *
 * @param[in] reserve How much of the send path's capacity to leave free for
 *                    other callers. The scheduler asks with a larger reserve
 *                    on behalf of its lower queues, so that a saturated send
 *                    path does not stall every queue at once - which would
 *                    hand the high queue the low queue's worst-case delay.
 */
typedef bool (*tx_sched_ready_fn)(uint8_t reserve);

/**
 * @brief Per-queue counters.
 *
 * The sojourn figures are the delay the scheduler itself adds - how long a
 * packet sat waiting for its turn. Measured here rather than inferred from an
 * end-to-end ping, which is dominated by the path beyond the bridge and
 * cannot resolve the millisecond-scale differences between these queues.
 */
typedef struct {
    uint32_t queued;        /*!< Packets accepted, cumulative */
    uint32_t sent;          /*!< Packets handed to the send function, cumulative */
    uint32_t dropped;       /*!< Packets refused because the queue was full, cumulative */
    uint16_t depth;         /*!< Packets waiting right now */
    uint16_t peak;          /*!< Deepest the queue reached this window */
    uint32_t wait_avg_us;   /*!< Mean time queued, this window */
    uint32_t wait_max_us;   /*!< Worst time queued, this window */
} tx_sched_queue_stats_t;

/**
 * @brief Start the scheduler task.
 *
 * @param[in] send Callback used to transmit each packet. Must not be NULL.
 * @param[in] ready Callback asked before each packet is dequeued. May be NULL
 *                  to send unconditionally.
 *
 * @return
 *      - ESP_OK on success
 *      - ESP_ERR_INVALID_ARG if @p send is NULL
 *      - ESP_ERR_INVALID_STATE if already started
 *      - ESP_ERR_NO_MEM if the task could not be created
 */
esp_err_t tx_sched_start(tx_sched_send_fn send, tx_sched_ready_fn ready);

/**
 * @brief Hand a packet to the scheduler.
 *
 * @note Takes ownership of @p buffer, which must have been allocated with
 *       malloc(). It is freed once transmitted, and also when the packet is
 *       dropped, so the caller must never free or reuse it.
 *
 * @param[in] buffer Frame payload.
 * @param[in] len Frame length in bytes.
 * @param[in] queue Which class queue to place it in.
 *
 * @return
 *      - ESP_OK if queued
 *      - ESP_ERR_INVALID_STATE if the scheduler is not running
 *      - ESP_ERR_NO_MEM if the queue was full and the packet was dropped
 */
esp_err_t tx_sched_submit(void *buffer, uint16_t len, qos_queue_t queue);

/**
 * @brief Read one queue's counters.
 *
 * @note Read-only. The windowed fields (peak, wait_avg_us, wait_max_us) keep
 *       accumulating until the periodic report clears them, so a caller
 *       reading between reports sees the window so far, not a fresh one.
 *
 * @param[in] queue Queue to read.
 * @param[out] out Receives the counters.
 */
void tx_sched_get_stats(qos_queue_t queue, tx_sched_queue_stats_t *out);

#ifdef __cplusplus
}
#endif
