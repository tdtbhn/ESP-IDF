#include <string.h>
#include <stdio.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "flow_table.h"

/* Aging and reporting run on the same tick. */
#define SWEEP_PERIOD_US         (10 * 1000000)

/* Idle time before a flow is dropped. TCP gets longer because a connection
 * can sit quiet and resume; UDP is generous too, since QUIC video streams are
 * long-lived UDP flows that a short timeout would tear down mid-session. */
#define TCP_IDLE_TIMEOUT_US     (60 * 1000000)
#define UDP_IDLE_TIMEOUT_US     (30 * 1000000)
#define OTHER_IDLE_TIMEOUT_US   (30 * 1000000)

/* A flow that only ever carried a handful of packets is almost certainly a
 * one-shot exchange - a DNS lookup is a query and a reply, done in
 * milliseconds. Holding those for the full idle timeout is what fills the
 * table: measured on a live link, 363 of 488 entries were single-exchange
 * lookups averaging 37 bytes each, which starved the real flows and made the
 * table start rejecting. Retire them quickly instead. */
#define TRANSIENT_PACKET_LIMIT  4
#define TRANSIENT_IDLE_TIMEOUT_US (5 * 1000000)

/* EWMA smoothing: new = old + (sample - old) / 8. Rates and inter-arrival
 * times computed from one or two packets swing wildly, and a classifier fed
 * on that would flap between decisions. */
#define EWMA_SHIFT              3

/* An idle flow can produce an enormous gap; clamping keeps one long pause
 * from dominating the smoothed value forever. */
#define IAT_SAMPLE_CLAMP_US     (10 * 1000000)

#define FLOW_INDEX_NONE         (-1)
#define TOP_FLOWS_REPORTED      8
/* An uncompressed IPv6 address is 39 characters; ADDR_STR_LEN adds the
 * brackets it is printed inside. Both include the terminator. */
#define IPV6_STR_LEN            40
#define ADDR_STR_LEN            42

#define IP_PROTO_TCP            6
#define IP_PROTO_UDP            17

static const char *TAG = "flow_tbl";

typedef struct {
    flow_stats_t stats;
    uint64_t prev_bytes;        /*!< Byte total at the previous sweep */
    int16_t next;               /*!< Next entry in the same bucket, or none */
    bool used;
} flow_entry_t;

/* Chained buckets over a fixed pool: deletion is O(1) with no tombstones,
 * which open addressing would have needed once flows start expiring. */
static flow_entry_t s_pool[FLOW_TABLE_SIZE];
static int16_t s_buckets[FLOW_TABLE_SIZE];
static int16_t s_free_head = FLOW_INDEX_NONE;
static flow_table_info_t s_info;
static bool s_initialised = false;

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static esp_timer_handle_t s_timer = NULL;

static void pool_init(void)
{
    for (int i = 0; i < FLOW_TABLE_SIZE; i++) {
        s_buckets[i] = FLOW_INDEX_NONE;
        s_pool[i].used = false;
        s_pool[i].next = (i + 1 < FLOW_TABLE_SIZE) ? (int16_t)(i + 1) : FLOW_INDEX_NONE;
    }
    s_free_head = 0;
    memset(&s_info, 0, sizeof(s_info));
    s_initialised = true;
}

/* FNV-1a over the key. Computed by the caller before taking the lock, since
 * it only depends on the packet. */
static uint32_t key_hash(const flow_key_t *key)
{
    const uint8_t *p = (const uint8_t *)key;
    uint32_t hash = 2166136261u;

    for (size_t i = 0; i < sizeof(*key); i++) {
        hash ^= p[i];
        hash *= 16777619u;
    }
    return hash;
}

/* Build the canonical key and report which direction this packet ran.
 * Ordering both endpoints the same way regardless of who sent the packet is
 * what makes one conversation a single entry instead of two. */
static bool key_from_packet(const packet_info_t *info, flow_key_t *key, flow_dir_t *dir)
{
    uint8_t src[FLOW_ADDR_LEN] = {0};
    uint8_t dst[FLOW_ADDR_LEN] = {0};

    if (info->l3 == PKT_L3_IPV4) {
        // Held big-endian so the byte-wise comparison below orders addresses
        // the same way a human would read them.
        src[0] = (info->src_ip >> 24) & 0xFF;
        src[1] = (info->src_ip >> 16) & 0xFF;
        src[2] = (info->src_ip >> 8) & 0xFF;
        src[3] = info->src_ip & 0xFF;
        dst[0] = (info->dst_ip >> 24) & 0xFF;
        dst[1] = (info->dst_ip >> 16) & 0xFF;
        dst[2] = (info->dst_ip >> 8) & 0xFF;
        dst[3] = info->dst_ip & 0xFF;
    } else if (info->l3 == PKT_L3_IPV6) {
        if (info->src_ip6 == NULL || info->dst_ip6 == NULL) {
            return false;
        }
        memcpy(src, info->src_ip6, FLOW_ADDR_LEN);
        memcpy(dst, info->dst_ip6, FLOW_ADDR_LEN);
    } else {
        return false;   // not IP: nothing to track
    }

    uint16_t src_port = info->has_ports ? info->src_port : 0;
    uint16_t dst_port = info->has_ports ? info->dst_port : 0;

    int cmp = memcmp(src, dst, FLOW_ADDR_LEN);
    bool src_is_a = (cmp < 0) || (cmp == 0 && src_port <= dst_port);

    memset(key, 0, sizeof(*key));
    key->l3 = (uint8_t)info->l3;
    key->ip_proto = info->ip_proto;

    if (src_is_a) {
        memcpy(key->addr_a, src, FLOW_ADDR_LEN);
        memcpy(key->addr_b, dst, FLOW_ADDR_LEN);
        key->port_a = src_port;
        key->port_b = dst_port;
        *dir = FLOW_DIR_A_TO_B;
    } else {
        memcpy(key->addr_a, dst, FLOW_ADDR_LEN);
        memcpy(key->addr_b, src, FLOW_ADDR_LEN);
        key->port_a = dst_port;
        key->port_b = src_port;
        *dir = FLOW_DIR_B_TO_A;
    }
    return true;
}

static uint32_t ewma_update(uint32_t current, uint32_t sample)
{
    if (current == 0) {
        return sample;
    }
    return current + (uint32_t)(((int32_t)sample - (int32_t)current) >> EWMA_SHIFT);
}

/* Caller holds the lock. */
static int16_t entry_find(uint32_t bucket, const flow_key_t *key)
{
    for (int16_t i = s_buckets[bucket]; i != FLOW_INDEX_NONE; i = s_pool[i].next) {
        if (memcmp(&s_pool[i].stats.key, key, sizeof(*key)) == 0) {
            return i;
        }
    }
    return FLOW_INDEX_NONE;
}

/* Caller holds the lock. */
static int16_t entry_create(uint32_t bucket, const flow_key_t *key, int64_t now_us)
{
    if (s_free_head == FLOW_INDEX_NONE) {
        return FLOW_INDEX_NONE;
    }

    int16_t idx = s_free_head;
    s_free_head = s_pool[idx].next;

    flow_entry_t *e = &s_pool[idx];
    memset(e, 0, sizeof(*e));
    e->stats.key = *key;
    e->stats.first_us = now_us;
    e->stats.last_us = now_us;
    // The 5-tuple is fixed for the life of the flow, so the class is settled
    // here once instead of being recomputed for every packet.
    e->stats.qos_class = (uint8_t)qos_classify(key->ip_proto, key->port_a, key->port_b);
    e->used = true;
    e->next = s_buckets[bucket];
    s_buckets[bucket] = idx;

    s_info.active++;
    s_info.created++;
    return idx;
}

qos_class_t flow_table_update(const packet_info_t *info, uint32_t len)
{
    flow_key_t key;
    flow_dir_t dir;

    if (info == NULL || !key_from_packet(info, &key, &dir)) {
        return QOS_CLASS_UNKNOWN;
    }

    // Hashing outside the lock: it depends only on the packet, and the
    // critical section disables interrupts.
    uint32_t bucket = key_hash(&key) & (FLOW_TABLE_SIZE - 1);
    int64_t now_us = esp_timer_get_time();

    portENTER_CRITICAL(&s_lock);
    if (!s_initialised) {
        portEXIT_CRITICAL(&s_lock);
        return QOS_CLASS_UNKNOWN;
    }

    int16_t idx = entry_find(bucket, &key);
    if (idx == FLOW_INDEX_NONE) {
        idx = entry_create(bucket, &key, now_us);
        if (idx == FLOW_INDEX_NONE) {
            // Table full. Dropping the packet from accounting is better than
            // scanning 512 entries for a victim with interrupts disabled;
            // the sweep will free space shortly. A rising count here is the
            // signal that FLOW_TABLE_SIZE is too small.
            s_info.rejected++;
            portEXIT_CRITICAL(&s_lock);
            // Untracked, but the class still follows from the 5-tuple, so the
            // packet can be queued correctly even without an entry.
            return qos_classify(key.ip_proto, key.port_a, key.port_b);
        }
    }

    flow_stats_t *st = &s_pool[idx].stats;
    int64_t gap = now_us - st->last_us;
    if (gap > 0 && st->packets[FLOW_DIR_A_TO_B] + st->packets[FLOW_DIR_B_TO_A] > 0) {
        if (gap > IAT_SAMPLE_CLAMP_US) {
            gap = IAT_SAMPLE_CLAMP_US;
        }
        st->iat_ewma_us = ewma_update(st->iat_ewma_us, (uint32_t)gap);
    }

    st->packets[dir]++;
    st->bytes[dir] += len;
    st->last_us = now_us;
    qos_class_t cls = (qos_class_t)st->qos_class;
    portEXIT_CRITICAL(&s_lock);

    return cls;
}

void flow_table_get_info(flow_table_info_t *out)
{
    if (out == NULL) {
        return;
    }
    portENTER_CRITICAL(&s_lock);
    *out = s_info;
    portEXIT_CRITICAL(&s_lock);
}

void flow_table_reset(void)
{
    portENTER_CRITICAL(&s_lock);
    pool_init();
    portEXIT_CRITICAL(&s_lock);
}

static int64_t idle_timeout_for(const flow_stats_t *st)
{
    // A flow that never grew past a couple of packets carried no conversation
    // worth remembering, so it is retired on a much shorter fuse than the
    // protocol default. This is what keeps one-shot lookups from occupying the
    // table for half a minute each.
    if (st->packets[FLOW_DIR_A_TO_B] + st->packets[FLOW_DIR_B_TO_A] <= TRANSIENT_PACKET_LIMIT) {
        return TRANSIENT_IDLE_TIMEOUT_US;
    }

    switch (st->key.ip_proto) {
    case IP_PROTO_TCP:
        return TCP_IDLE_TIMEOUT_US;
    case IP_PROTO_UDP:
        return UDP_IDLE_TIMEOUT_US;
    default:
        return OTHER_IDLE_TIMEOUT_US;
    }
}

/* Caller holds the lock. Unlink an entry from its bucket and return it to the
 * free list. */
static void entry_release(uint32_t bucket, int16_t idx, int16_t prev)
{
    if (prev == FLOW_INDEX_NONE) {
        s_buckets[bucket] = s_pool[idx].next;
    } else {
        s_pool[prev].next = s_pool[idx].next;
    }

    s_pool[idx].used = false;
    s_pool[idx].next = s_free_head;
    s_free_head = idx;

    s_info.active--;
    s_info.expired++;
}

/* RFC 5952 form: leading zeros dropped, the longest run of zero groups
 * collapsed to "::". Fully expanded addresses are 39 characters and pushed the
 * interesting fields off the end of the line; this typically halves them. */
static void format_ipv6(const uint8_t *addr, char *out, size_t out_len)
{
    uint16_t group[8];

    for (int i = 0; i < 8; i++) {
        group[i] = (uint16_t)((addr[i * 2] << 8) | addr[i * 2 + 1]);
    }

    // Only runs of two or more are collapsed: replacing a single zero group
    // saves no characters and makes addresses harder to compare by eye.
    int run_start = -1;
    int run_len = 0;
    for (int i = 0; i < 8; ) {
        if (group[i] != 0) {
            i++;
            continue;
        }
        int j = i;
        while (j < 8 && group[j] == 0) {
            j++;
        }
        if (j - i > run_len) {
            run_len = j - i;
            run_start = i;
        }
        i = j;
    }
    if (run_len < 2) {
        run_start = -1;
    }

    size_t pos = 0;
    for (int i = 0; i < 8 && pos + 1 < out_len; i++) {
        if (run_start >= 0 && i >= run_start && i < run_start + run_len) {
            // One colon here plus the one the following group prints makes
            // the "::"; a run reaching the end gets its second colon below.
            if (i == run_start) {
                pos += snprintf(out + pos, out_len - pos, ":");
            }
            continue;
        }
        pos += snprintf(out + pos, out_len - pos, "%s%x", (i == 0) ? "" : ":", group[i]);
    }
    if (run_start >= 0 && run_start + run_len == 8 && pos + 1 < out_len) {
        snprintf(out + pos, out_len - pos, ":");
    }
}

static void format_addr(const uint8_t *addr, uint8_t l3, char *out, size_t out_len)
{
    if (l3 == PKT_L3_IPV4) {
        snprintf(out, out_len, "%u.%u.%u.%u", addr[0], addr[1], addr[2], addr[3]);
        return;
    }

    // Bracketed, because these are printed with ":port" appended and an
    // address ending in "::" would otherwise run into it as ":::443".
    char body[IPV6_STR_LEN];
    format_ipv6(addr, body, sizeof(body));
    snprintf(out, out_len, "[%s]", body);
}

/* Byte counts run into the hundreds of megabytes; the exact digit is noise.
 *
 * Buffers must be BYTES_STR_LEN: the widest output is a full 64-bit count in
 * gibibytes, which is 11 digits plus ".9G" and the terminator. Real counters
 * never come close, but the size has to cover what the format can produce,
 * not what the hardware is expected to reach. */
#define BYTES_STR_LEN   20

static void format_bytes(uint64_t bytes, char *out, size_t out_len)
{
    if (bytes >= (1ULL << 30)) {
        snprintf(out, out_len, "%" PRIu64 ".%" PRIu64 "G", bytes >> 30, ((bytes >> 20) & 1023) * 10 / 1024);
    } else if (bytes >= (1ULL << 20)) {
        snprintf(out, out_len, "%" PRIu64 ".%" PRIu64 "M", bytes >> 20, ((bytes >> 10) & 1023) * 10 / 1024);
    } else if (bytes >= 1024) {
        snprintf(out, out_len, "%" PRIu64 "K", bytes >> 10);
    } else {
        snprintf(out, out_len, "%" PRIu64 "B", bytes);
    }
}

static const char *proto_name(uint8_t ip_proto)
{
    switch (ip_proto) {
    case IP_PROTO_TCP: return "TCP";
    case IP_PROTO_UDP: return "UDP";
    default:           return "IP";
    }
}

static void log_flow(int rank, const flow_stats_t *st)
{
    char addr_a[ADDR_STR_LEN];
    char addr_b[ADDR_STR_LEN];
    char total[BYTES_STR_LEN];

    format_addr(st->key.addr_a, st->key.l3, addr_a, sizeof(addr_a));
    format_addr(st->key.addr_b, st->key.l3, addr_b, sizeof(addr_b));
    format_bytes(st->bytes[FLOW_DIR_A_TO_B] + st->bytes[FLOW_DIR_B_TO_A], total, sizeof(total));

    uint32_t rate = st->rate_bps_ewma;

    ESP_LOGI(TAG, "%d %-5s %" PRIu32 ".%" PRIu32 " Mbps  %-7s iat %" PRIu32 "us  %s %s:%u <-> %s:%u",
             rank, qos_class_name((qos_class_t)st->qos_class),
             rate / 1000000, (rate % 1000000) / 100000, total, st->iat_ewma_us,
             proto_name(st->key.ip_proto),
             addr_a, st->key.port_a, addr_b, st->key.port_b);
}

/* Insert a flow into the running "busiest this window" list. */
static void top_offer(flow_stats_t *top, uint64_t *top_delta, uint64_t delta, const flow_stats_t *st)
{
    for (int slot = 0; slot < TOP_FLOWS_REPORTED; slot++) {
        if (delta > top_delta[slot]) {
            for (int shift = TOP_FLOWS_REPORTED - 1; shift > slot; shift--) {
                top_delta[shift] = top_delta[shift - 1];
                top[shift] = top[shift - 1];
            }
            top_delta[slot] = delta;
            top[slot] = *st;
            return;
        }
    }
}

static void sweep_timer_cb(void *arg)
{
    // Static rather than automatic: a flow_stats_t is about 100 bytes, and the
    // esp_timer task this runs on has a small shared stack. Safe because
    // esp_timer runs its callbacks one at a time in that single task, so there
    // is never a second pass in flight - but they must be cleared on entry,
    // since static storage keeps the previous window's values.
    static flow_stats_t top[TOP_FLOWS_REPORTED];
    static uint64_t top_delta[TOP_FLOWS_REPORTED];
    static uint64_t class_bytes[QOS_CLASS_MAX];
    static uint32_t class_flows[QOS_CLASS_MAX];

    memset(top, 0, sizeof(top));
    memset(top_delta, 0, sizeof(top_delta));
    memset(class_bytes, 0, sizeof(class_bytes));
    memset(class_flows, 0, sizeof(class_flows));

    int64_t now_us = esp_timer_get_time();

    for (uint32_t bucket = 0; bucket < FLOW_TABLE_SIZE; bucket++) {
        // Locked per bucket, not per entry and not across the whole table.
        // Per entry would be wrong: releasing the head while another core
        // pushed a new flow onto the same bucket would unlink that new flow
        // and leak its pool slot. Across the whole table would be far too
        // long to hold interrupts off. Chains average well under one entry,
        // so a bucket is a naturally tiny critical section.
        portENTER_CRITICAL(&s_lock);
        int16_t prev = FLOW_INDEX_NONE;
        int16_t idx = s_buckets[bucket];

        while (idx != FLOW_INDEX_NONE) {
            flow_entry_t *e = &s_pool[idx];
            int16_t next = e->next;

            if (now_us - e->stats.last_us > idle_timeout_for(&e->stats)) {
                entry_release(bucket, idx, prev);
            } else {
                uint64_t total = e->stats.bytes[FLOW_DIR_A_TO_B] + e->stats.bytes[FLOW_DIR_B_TO_A];
                uint64_t delta = total - e->prev_bytes;
                e->prev_bytes = total;
                // Bytes this window -> bits per second.
                e->stats.rate_bps_ewma = ewma_update(e->stats.rate_bps_ewma,
                                                     (uint32_t)((delta * 8) / (SWEEP_PERIOD_US / 1000000)));
                top_offer(top, top_delta, delta, &e->stats);

                uint8_t cls = e->stats.qos_class;
                if (cls < QOS_CLASS_MAX) {
                    class_bytes[cls] += delta;
                    class_flows[cls]++;
                }
                prev = idx;
            }
            idx = next;
        }
        portEXIT_CRITICAL(&s_lock);
    }

    flow_table_info_t info;
    flow_table_get_info(&info);

    // One line for the whole class breakdown. Classes that moved nothing this
    // window are omitted rather than printed as zeroes - an idle class says
    // nothing, and a dozen such lines buried the ones that mattered.
    char classes[160];
    size_t pos = 0;
    for (int cls = 0; cls < QOS_CLASS_MAX && pos + 1 < sizeof(classes); cls++) {
        if (class_bytes[cls] == 0) {
            continue;
        }
        char vol[BYTES_STR_LEN];
        format_bytes(class_bytes[cls], vol, sizeof(vol));
        pos += snprintf(classes + pos, sizeof(classes) - pos, "  %s %" PRIu32 "f/%s%s",
                        qos_class_name((qos_class_t)cls), class_flows[cls], vol,
                        qos_queue_for((qos_class_t)cls) == QOS_QUEUE_HIGH ? "(HI)" : "");
    }

    ESP_LOGI(TAG, "%" PRIu32 " flows (%" PRIu32 " new, %" PRIu32 " expired, %" PRIu32 " rejected)%s",
             info.active, info.created, info.expired, info.rejected, classes);

    for (int i = 0; i < TOP_FLOWS_REPORTED; i++) {
        if (top_delta[i] > 0) {
            log_flow(i + 1, &top[i]);
        }
    }
}

esp_err_t flow_table_start(void)
{
    ESP_RETURN_ON_FALSE(s_timer == NULL, ESP_ERR_INVALID_STATE, TAG, "already started");

    portENTER_CRITICAL(&s_lock);
    pool_init();
    portEXIT_CRITICAL(&s_lock);

    const esp_timer_create_args_t args = {
        .callback = sweep_timer_cb,
        .name = "flow_sweep",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&args, &s_timer), TAG, "timer create failed");
    return esp_timer_start_periodic(s_timer, SWEEP_PERIOD_US);
}
