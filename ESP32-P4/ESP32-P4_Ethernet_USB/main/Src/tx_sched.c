#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "tx_sched.h"

/* Depth is a latency budget, not a throughput knob. 32 full-size frames is
 * about 4 ms of 100Mbit line time; going deeper would mostly add standing
 * queue delay, and would also pin more Ethernet RX buffers in flight. */
#define QUEUE_DEPTH             32

/* Deficit round robin. The quantum must be at least one MTU, otherwise a
 * round can end without sending anything and the scheduler stops being O(1)
 * per packet. The ratio between the two quanta is the bandwidth share the
 * queues get when both are backlogged. */
#define MTU_BYTES               1514
#define QUANTUM_HIGH            (MTU_BYTES * 4)
#define QUANTUM_LOW             (MTU_BYTES)

#define TASK_STACK_SIZE         4096

/* Must sit below the task that consumes what this one produces - the TinyUSB
 * device task runs at 5. Placed above it, this task drains its queues in a
 * tight loop and starves the very stack it is feeding, overrunning TinyUSB's
 * event queue until the stack starts discarding events. It must also stay
 * below the Ethernet RX task, where a missed packet is lost outright rather
 * than merely delayed. */
#define TASK_PRIORITY           4
#define TASK_CORE               0
#define IDLE_WAIT_MS            100

/* How long to back off when the send path is saturated. Long enough to let
 * the USB stack make progress, short enough not to add visible delay. */
#define BUSY_WAIT_MS            2
#define REPORT_PERIOD_US        (10 * 1000000)

static const char *TAG = "tx_sched";

typedef struct {
    void *buffer;
    uint16_t len;
    int64_t enqueued_us;    /*!< Stamped on submit, so the wait can be measured on dequeue */
} pkt_desc_t;

typedef struct {
    pkt_desc_t slots[QUEUE_DEPTH];
    uint16_t head;
    uint16_t tail;
    uint16_t count;
    int32_t deficit;
    uint32_t queued;
    uint32_t sent;
    uint32_t dropped;

    /* Cleared by each report, so these describe the last window rather than
     * all of time. An all-time peak stops carrying information the moment it
     * has been touched once. */
    uint16_t peak;
    uint64_t wait_sum_us;
    uint32_t wait_count;
    uint32_t wait_max_us;
} pkt_queue_t;

/* How much of the send path each queue leaves free for the other. The high
 * queue reserves nothing and may fill the send path; the low queue stops
 * short, keeping room for a latency-sensitive packet even while bulk traffic
 * saturates the link.
 *
 * Without this, one shared backpressure threshold stalls both queues at the
 * same instant, and the high queue inherits the low queue's worst case - it
 * was measured at 63 ms that way, against 20 us when the path was clear. */
#define RESERVE_HIGH            0
#define RESERVE_LOW             2

static pkt_queue_t s_queues[QOS_QUEUE_MAX];
static const int32_t s_quantum[QOS_QUEUE_MAX] = { QUANTUM_HIGH, QUANTUM_LOW };
static const uint8_t s_reserve[QOS_QUEUE_MAX] = { RESERVE_HIGH, RESERVE_LOW };

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t s_task = NULL;
static tx_sched_send_fn s_send = NULL;
static tx_sched_ready_fn s_ready = NULL;
static esp_timer_handle_t s_timer = NULL;

/* Caller holds the lock. */
static bool queue_pop(pkt_queue_t *q, pkt_desc_t *out)
{
    if (q->count == 0) {
        return false;
    }
    *out = q->slots[q->head];
    q->head = (q->head + 1) % QUEUE_DEPTH;
    q->count--;
    return true;
}

esp_err_t tx_sched_submit(void *buffer, uint16_t len, qos_queue_t queue)
{
    if (s_task == NULL || queue >= QOS_QUEUE_MAX) {
        free(buffer);
        return ESP_ERR_INVALID_STATE;
    }

    pkt_queue_t *q = &s_queues[queue];
    bool accepted = false;
    int64_t now_us = esp_timer_get_time();

    portENTER_CRITICAL(&s_lock);
    if (q->count < QUEUE_DEPTH) {
        q->slots[q->tail] = (pkt_desc_t) { .buffer = buffer, .len = len, .enqueued_us = now_us };
        q->tail = (q->tail + 1) % QUEUE_DEPTH;
        q->count++;
        if (q->count > q->peak) {
            q->peak = q->count;
        }
        q->queued++;
        accepted = true;
    } else {
        q->dropped++;
    }
    portEXIT_CRITICAL(&s_lock);

    if (!accepted) {
        // Tail drop. Nothing downstream will ever see this buffer, so it has
        // to be released right here.
        free(buffer);
        return ESP_ERR_NO_MEM;
    }

    xTaskNotifyGive(s_task);
    return ESP_OK;
}

/* One deficit round robin pass over both queues.
 *
 * Each queue accumulates its quantum, then sends while its credit covers the
 * packet at the head. Credit left over carries into the next round, which is
 * what keeps the long-run share proportional to the quanta regardless of how
 * packet sizes differ between queues. An empty queue forfeits its credit so
 * an idle flow cannot bank up a burst.
 *
 * @return true if anything was sent.
 */
static bool drr_round(void)
{
    bool sent_any = false;

    for (int i = 0; i < QOS_QUEUE_MAX; i++) {
        pkt_queue_t *q = &s_queues[i];

        // Asked per queue, not once for the whole round: a send path too full
        // for bulk traffic may still have room reserved for the high queue,
        // and stopping the round outright would throw that room away.
        bool ready = (s_ready == NULL) || s_ready(s_reserve[i]);

        portENTER_CRITICAL(&s_lock);
        bool empty = (q->count == 0);
        if (empty) {
            q->deficit = 0;
        } else if (ready) {
            // Credit is granted only to a queue that can actually spend it.
            // Adding a quantum and then bailing would inflate the deficit
            // every round spent waiting, and the queue would dump one huge
            // burst the moment the send path recovered, wrecking the share
            // the quanta are meant to set.
            q->deficit += s_quantum[i];
        }
        portEXIT_CRITICAL(&s_lock);

        while (!empty && ready) {
            pkt_desc_t desc;
            bool got = false;

            // Asked again before each dequeue, so a packet the send path
            // cannot take stays queued where the scheduler still controls its
            // order, rather than being pushed downstream and dropped there.
            // Only this queue stops; the round carries on to the next one.
            if (s_ready != NULL && !s_ready(s_reserve[i])) {
                break;
            }

            // Read outside the lock: esp_timer_get_time() is cheap but there
            // is no reason to hold interrupts off across it. The cost is that
            // a producer on the other core can stamp and enqueue a packet
            // after this read, so the packet popped below may carry a later
            // timestamp than `now_us` - see the clamp where the wait is
            // computed.
            int64_t now_us = esp_timer_get_time();

            portENTER_CRITICAL(&s_lock);
            if (q->count > 0 && (int32_t)q->slots[q->head].len <= q->deficit) {
                got = queue_pop(q, &desc);
                if (got) {
                    q->deficit -= desc.len;
                    q->sent++;

                    // Clamped, not cast: a packet enqueued after the clock
                    // read above yields a negative difference, and casting
                    // that to unsigned produced a ~4.29e9 sample that swamped
                    // both the mean and the maximum. Such a packet has by
                    // definition waited almost no time, so zero is the honest
                    // value rather than a workaround.
                    int64_t elapsed = now_us - desc.enqueued_us;
                    uint32_t wait = (elapsed > 0) ? (uint32_t)elapsed : 0;
                    q->wait_sum_us += wait;
                    q->wait_count++;
                    if (wait > q->wait_max_us) {
                        q->wait_max_us = wait;
                    }
                }
            }
            portEXIT_CRITICAL(&s_lock);

            if (!got) {
                break;
            }

            // Sending happens outside the lock: the callback can block, and
            // holding a spinlock across it would disable interrupts for the
            // whole USB transfer.
            s_send(desc.buffer, desc.len);
            sent_any = true;
        }
    }
    return sent_any;
}

static bool queues_empty(void)
{
    bool empty;

    portENTER_CRITICAL(&s_lock);
    empty = (s_queues[QOS_QUEUE_HIGH].count == 0) && (s_queues[QOS_QUEUE_LOW].count == 0);
    portEXIT_CRITICAL(&s_lock);
    return empty;
}

static void tx_task(void *arg)
{
    while (1) {
        if (queues_empty()) {
            // Woken by a submit, or by the timeout as a backstop so a lost
            // notification can never wedge the queues permanently.
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(IDLE_WAIT_MS));
        }

        if (!drr_round() && !queues_empty()) {
            // Packets are waiting but nothing moved, so the send path is
            // saturated. Yield instead of spinning on it.
            vTaskDelay(pdMS_TO_TICKS(BUSY_WAIT_MS));
        }
    }
}

/* Caller holds the lock. */
static void snapshot(const pkt_queue_t *q, tx_sched_queue_stats_t *out)
{
    *out = (tx_sched_queue_stats_t) {
        .queued = q->queued,
        .sent = q->sent,
        .dropped = q->dropped,
        .depth = q->count,
        .peak = q->peak,
        .wait_avg_us = q->wait_count ? (uint32_t)(q->wait_sum_us / q->wait_count) : 0,
        .wait_max_us = q->wait_max_us,
    };
}

void tx_sched_get_stats(qos_queue_t queue, tx_sched_queue_stats_t *out)
{
    if (queue >= QOS_QUEUE_MAX || out == NULL) {
        return;
    }

    portENTER_CRITICAL(&s_lock);
    snapshot(&s_queues[queue], out);
    portEXIT_CRITICAL(&s_lock);
}

static void report_timer_cb(void *arg)
{
    static const char *names[QOS_QUEUE_MAX] = { "HIGH", "LOW " };

    for (int i = 0; i < QOS_QUEUE_MAX; i++) {
        pkt_queue_t *q = &s_queues[i];
        tx_sched_queue_stats_t st;

        // Read and cleared together, so a packet dequeued between the two
        // cannot be counted in one window and cleared out of the next.
        portENTER_CRITICAL(&s_lock);
        snapshot(q, &st);
        q->peak = q->count;
        q->wait_sum_us = 0;
        q->wait_count = 0;
        q->wait_max_us = 0;
        portEXIT_CRITICAL(&s_lock);

        if (st.queued == 0) {
            continue;
        }
        ESP_LOGI(TAG, "%s %" PRIu32 " pkt, %" PRIu32 " drop, depth %u/%u, wait %" PRIu32 "/%" PRIu32 " us",
                 names[i], st.queued, st.dropped, st.depth, st.peak, st.wait_avg_us, st.wait_max_us);
    }
}

esp_err_t tx_sched_start(tx_sched_send_fn send, tx_sched_ready_fn ready)
{
    ESP_RETURN_ON_FALSE(send != NULL, ESP_ERR_INVALID_ARG, TAG, "send cannot be NULL");
    ESP_RETURN_ON_FALSE(s_task == NULL, ESP_ERR_INVALID_STATE, TAG, "already started");

    memset(s_queues, 0, sizeof(s_queues));
    s_send = send;
    s_ready = ready;

    if (xTaskCreatePinnedToCore(tx_task, "tx_sched", TASK_STACK_SIZE, NULL,
                                TASK_PRIORITY, &s_task, TASK_CORE) != pdPASS) {
        s_send = NULL;
        s_ready = NULL;
        return ESP_ERR_NO_MEM;
    }

    const esp_timer_create_args_t args = {
        .callback = report_timer_cb,
        .name = "tx_report",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&args, &s_timer), TAG, "timer create failed");
    return esp_timer_start_periodic(s_timer, REPORT_PERIOD_US);
}
