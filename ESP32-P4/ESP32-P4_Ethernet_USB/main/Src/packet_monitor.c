#include <string.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "packet_monitor.h"
#include "packet_parser.h"

/* Reporting period. Rates are derived from this, so changing it here is
 * enough - nothing else hard-codes the window length. */
#define REPORT_PERIOD_US        (10 * 1000000)

static const char *TAG = "pkt_mon";

/* Counters are updated from the Ethernet RX task and the TinyUSB task, which
 * run on different cores. A spinlock rather than per-field atomics: several
 * fields change per frame, and the reporter needs a snapshot where packets,
 * bytes and the protocol tallies all agree with each other. */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static packet_stats_t s_stats[PKT_DIR_MAX];
static esp_timer_handle_t s_timer = NULL;

/* Bytes seen at the previous report, so rates come from the delta. */
static uint64_t s_prev_bytes[PKT_DIR_MAX];

void packet_monitor_record(pkt_dir_t dir, const uint8_t *frame, uint32_t len)
{
    if (dir >= PKT_DIR_MAX || frame == NULL) {
        return;
    }

    // Parsed before taking the lock: the critical section disables interrupts,
    // so it stays a handful of increments and never spans header walking.
    packet_info_t info;
    packet_parse(frame, len, &info);

    packet_stats_t *stats = &s_stats[dir];

    portENTER_CRITICAL(&s_lock);
    stats->packets++;
    stats->bytes += len;

    switch (info.l3) {
    case PKT_L3_ARP:  stats->arp++;   break;
    case PKT_L3_IPV4: stats->ipv4++;  break;
    case PKT_L3_IPV6: stats->ipv6++;  break;
    default:          stats->other++; break;
    }

    switch (info.l4) {
    case PKT_L4_TCP:   stats->tcp++;   break;
    case PKT_L4_UDP:   stats->udp++;   break;
    case PKT_L4_ICMP:  stats->icmp++;  break;
    case PKT_L4_OTHER: stats->other++; break;
    default: break;
    }

    portEXIT_CRITICAL(&s_lock);
}

void packet_monitor_get(pkt_dir_t dir, packet_stats_t *out)
{
    if (dir >= PKT_DIR_MAX || out == NULL) {
        return;
    }

    portENTER_CRITICAL(&s_lock);
    *out = s_stats[dir];
    portEXIT_CRITICAL(&s_lock);
}

void packet_monitor_reset(void)
{
    portENTER_CRITICAL(&s_lock);
    memset(s_stats, 0, sizeof(s_stats));
    portEXIT_CRITICAL(&s_lock);

    memset(s_prev_bytes, 0, sizeof(s_prev_bytes));
}

/* Mbit/s scaled by 10, for one decimal place without floating point.
 * bits / seconds = (bytes * 8) / (period_us / 1e6), and dividing that by 1e6
 * to reach Mbit/s cancels the 1e6, leaving bytes * 8 / period_us. The
 * arithmetic is 64-bit, so a full window at line rate cannot overflow. */
static uint32_t rate_mbps_x10(uint64_t delta_bytes)
{
    return (uint32_t)((delta_bytes * 8 * 10) / REPORT_PERIOD_US);
}

/* Mebibytes scaled by 10. Cumulative byte counts run to hundreds of millions
 * within minutes, where the exact digit carries no information the rate does
 * not already give. */
static uint32_t mib_x10(uint64_t bytes)
{
    return (uint32_t)((bytes * 10) >> 20);
}

static void report_timer_cb(void *arg)
{
    packet_stats_t rx, tx;

    packet_monitor_get(PKT_DIR_RX, &rx);
    packet_monitor_get(PKT_DIR_TX, &tx);

    // Counters only ever grow, except across a packet_monitor_reset(), which
    // would otherwise underflow the subtraction into an absurd rate.
    uint32_t rx_rate = rate_mbps_x10(rx.bytes >= s_prev_bytes[PKT_DIR_RX] ? rx.bytes - s_prev_bytes[PKT_DIR_RX] : rx.bytes);
    uint32_t tx_rate = rate_mbps_x10(tx.bytes >= s_prev_bytes[PKT_DIR_TX] ? tx.bytes - s_prev_bytes[PKT_DIR_TX] : tx.bytes);
    s_prev_bytes[PKT_DIR_RX] = rx.bytes;
    s_prev_bytes[PKT_DIR_TX] = tx.bytes;

    uint32_t rx_mib = mib_x10(rx.bytes);
    uint32_t tx_mib = mib_x10(tx.bytes);

    ESP_LOGI(TAG, "rx %" PRIu32 ".%" PRIu32 " Mbps  %" PRIu64 " pkt  %" PRIu32 ".%" PRIu32 " MiB"
             "   |   tx %" PRIu32 ".%" PRIu32 " Mbps  %" PRIu64 " pkt  %" PRIu32 ".%" PRIu32 " MiB",
             rx_rate / 10, rx_rate % 10, rx.packets, rx_mib / 10, rx_mib % 10,
             tx_rate / 10, tx_rate % 10, tx.packets, tx_mib / 10, tx_mib % 10);

    // RX only: it sees the whole segment, so it is the wider view, and the TX
    // tallies were near-mirrors of it. The per-class breakdown from the flow
    // table is what actually differs from this line.
    ESP_LOGI(TAG, "rx v4 %" PRIu32 "  v6 %" PRIu32 "  tcp %" PRIu32 "  udp %" PRIu32
             "  icmp %" PRIu32 "  arp %" PRIu32,
             rx.ipv4, rx.ipv6, rx.tcp, rx.udp, rx.icmp, rx.arp);
}

esp_err_t packet_monitor_start(void)
{
    ESP_RETURN_ON_FALSE(s_timer == NULL, ESP_ERR_INVALID_STATE, TAG, "already started");

    const esp_timer_create_args_t args = {
        .callback = report_timer_cb,
        .name = "pkt_report",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&args, &s_timer), TAG, "timer create failed");
    return esp_timer_start_periodic(s_timer, REPORT_PERIOD_US);
}
