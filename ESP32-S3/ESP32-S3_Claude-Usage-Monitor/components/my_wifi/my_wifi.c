#include "my_wifi.h"

#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "my_wifi";

#define NVS_NAMESPACE   "my_wifi"
#define NVS_KEY         "profiles"
#define STORE_VERSION   1
#define HOSTNAME        "claude-monitor"

#define TRIAL_MAX_ATTEMPTS  3       /* tries for a network typed in by the user before giving up */
#define ATTEMPT_TIMEOUT_MS  20000   /* esp_wifi_connect() produced neither CONNECTED nor DISCONNECTED */
#define IP_TIMEOUT_MS       15000   /* associated but DHCP never answered */
#define QUICK_RETRY_MS      500     /* same AP: most likely a glitch */
#define ROTATE_RETRY_MS     200     /* go straight on to the next saved network */
#define BACKOFF_MAX_MS      8000    /* longest pause between laps over the saved networks */
#define RSSI_POLL_MS        3000
#define SCAN_RETRY_MS       500
#define SCAN_RETRY_MAX      10
#define SCAN_TIMEOUT_MS     10000
#define SCAN_RAW_MAX        40

/* ------------------------------------------------------------------ */
/*  Saved networks                                                      */
/* ------------------------------------------------------------------ */

typedef struct {
    char ssid[33];
    char pass[65];
} profile_t;

typedef struct {
    uint8_t   version;
    uint8_t   count;
    profile_t p[MY_WIFI_MAX_PROFILES];   /* most recently used first */
} store_t;

typedef enum {
    MSG_STA_START,
    MSG_STA_CONNECTED,
    MSG_STA_DISCONNECTED,
    MSG_GOT_IP,
    MSG_SCAN_DONE,
    MSG_CONNECT,        /* from my_wifi_connect() */
    MSG_SCAN,           /* from my_wifi_scan() */
} msg_type_t;

typedef struct {
    msg_type_t type;
    uint8_t    reason;  /* MSG_STA_DISCONNECTED */
    uint32_t   ip;      /* MSG_GOT_IP */
    profile_t  prof;    /* MSG_CONNECT */
} msg_t;

/* Shared with other tasks; every access goes through s_lock. */
static SemaphoreHandle_t s_lock;
static my_wifi_status_t  s_st;
static my_wifi_ap_t      s_scan[MY_WIFI_SCAN_MAX];
static size_t            s_scan_n;
static store_t           s_store;   /* only the manager task writes it */

static QueueHandle_t s_q;
static bool          s_started;

/* Owned by the manager task. */
static struct {
    profile_t  active;            /* network of the attempt in progress / the link in use */
    bool       trial;             /* active comes from my_wifi_connect(), not from the store */
    profile_t  trial_prof;
    int        trial_attempts;

    int        cur;               /* store index tried by the background reconnect */
    int        fails;             /* consecutive failures since the last success */
    int        same_fails;        /* failures on the current profile */
    int        tried;             /* profiles tried since the last backoff pause */
    int        laps;              /* backoff pauses since the last success */

    bool       link_up;           /* associated (maybe no IP yet) */
    bool       retry_pending;     TickType_t retry_at;
    bool       attempt_pending;   TickType_t attempt_deadline;
    bool       ip_pending;        TickType_t ip_deadline;
    bool       scan_pending;      TickType_t scan_at;  int scan_tries;
    bool       scanning;          TickType_t scan_deadline;
    TickType_t rssi_at;
} ctl;

static inline TickType_t after_ms(uint32_t ms) { return xTaskGetTickCount() + pdMS_TO_TICKS(ms); }
static inline bool due(TickType_t when) { return (int32_t)(xTaskGetTickCount() - when) >= 0; }

/* ------------------------------------------------------------------ */
/*  Status                                                              */
/* ------------------------------------------------------------------ */

static void st_set(my_wifi_state_t state, my_wifi_err_t err, const char *ssid)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.state = state;
    s_st.err   = err;
    if (ssid) strlcpy(s_st.ssid, ssid, sizeof(s_st.ssid));
    if (state != MY_WIFI_CONNECTED) s_st.ip = 0;
    s_st.seq++;
    xSemaphoreGive(s_lock);
}

void my_wifi_get_status(my_wifi_status_t *out)
{
    if (!out) return;
    if (!s_lock) {
        memset(out, 0, sizeof(*out));   /* state = MY_WIFI_INIT */
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_st;
    xSemaphoreGive(s_lock);
}

size_t my_wifi_get_scan_results(my_wifi_ap_t *out, size_t max)
{
    if (!out || !s_lock) return 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const size_t n = s_scan_n < max ? s_scan_n : max;
    memcpy(out, s_scan, n * sizeof(out[0]));
    xSemaphoreGive(s_lock);
    return n;
}

bool my_wifi_is_saved(const char *ssid)
{
    if (!ssid || !s_lock) return false;
    bool found = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_store.count; i++) {
        if (strcmp(s_store.p[i].ssid, ssid) == 0) { found = true; break; }
    }
    xSemaphoreGive(s_lock);
    return found;
}

/* ------------------------------------------------------------------ */
/*  NVS                                                                 */
/* ------------------------------------------------------------------ */

static void store_load(void)
{
    store_t tmp;
    size_t len = sizeof(tmp);
    nvs_handle_t h;

    memset(&tmp, 0, sizeof(tmp));
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_blob(h, NVS_KEY, &tmp, &len) != ESP_OK || len != sizeof(tmp) ||
            tmp.version != STORE_VERSION || tmp.count > MY_WIFI_MAX_PROFILES) {
            memset(&tmp, 0, sizeof(tmp));
        }
        nvs_close(h);
    }
    for (int i = 0; i < MY_WIFI_MAX_PROFILES; i++) {
        tmp.p[i].ssid[sizeof(tmp.p[i].ssid) - 1] = '\0';
        tmp.p[i].pass[sizeof(tmp.p[i].pass) - 1] = '\0';
    }
    tmp.version = STORE_VERSION;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_store = tmp;
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "%d saved network(s)", tmp.count);
}

static void store_save(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, NVS_KEY, &s_store, sizeof(s_store));
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "saving networks failed: %s", esp_err_to_name(err));
}

/* Put `p` first (replacing a stored entry with the same SSID) and persist. */
static void store_promote(const profile_t *p)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int idx = s_store.count;
    for (int i = 0; i < s_store.count; i++) {
        if (strcmp(s_store.p[i].ssid, p->ssid) == 0) { idx = i; break; }
    }
    if (idx == s_store.count) {
        if (s_store.count < MY_WIFI_MAX_PROFILES) s_store.count++;
        else idx = MY_WIFI_MAX_PROFILES - 1;   /* full: drop the least recently used */
    }
    memmove(&s_store.p[1], &s_store.p[0], (size_t)idx * sizeof(profile_t));
    s_store.p[0] = *p;
    xSemaphoreGive(s_lock);
    store_save();
}

/* ------------------------------------------------------------------ */
/*  Connecting                                                          */
/* ------------------------------------------------------------------ */

static my_wifi_err_t map_reason(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
        return MY_WIFI_ERR_AUTH;
    case WIFI_REASON_NO_AP_FOUND:
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
        return MY_WIFI_ERR_NO_AP;
    default:
        return MY_WIFI_ERR_OTHER;
    }
}

static void schedule_retry(uint32_t ms)
{
    ctl.retry_pending = true;
    ctl.retry_at = after_ms(ms);
}

static void connect_current(void)
{
    profile_t p;
    if (ctl.trial) {
        p = ctl.trial_prof;
    } else {
        if (s_store.count == 0) {
            st_set(MY_WIFI_NO_CREDENTIALS, MY_WIFI_ERR_NONE, "");
            return;
        }
        if (ctl.cur >= s_store.count) ctl.cur = 0;
        p = s_store.p[ctl.cur];
    }
    ctl.active = p;
    st_set(MY_WIFI_CONNECTING, MY_WIFI_ERR_NONE, p.ssid);

    wifi_config_t cfg = {0};
    strlcpy((char *)cfg.sta.ssid, p.ssid, sizeof(cfg.sta.ssid));
    strlcpy((char *)cfg.sta.password, p.pass, sizeof(cfg.sta.password));
    /* No BSSID / channel pinned: scan every channel and take the strongest AP of this SSID, so
       a different router (or a mesh node) at another place is found without any change. */
    cfg.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    cfg.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    cfg.sta.threshold.authmode = p.pass[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    cfg.sta.pmf_cfg.capable = true;
    cfg.sta.pmf_cfg.required = false;
    cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;

    if (ctl.link_up || ctl.attempt_pending) {
        esp_wifi_disconnect();   /* the resulting ASSOC_LEAVE event is ignored */
        ctl.link_up = false;
    }
    ctl.ip_pending = false;

    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    if (err == ESP_OK) err = esp_wifi_connect();
    if (err != ESP_OK) ESP_LOGE(TAG, "connect to '%s' failed to start: %s", p.ssid, esp_err_to_name(err));

    /* If the driver stays silent the watchdog turns it into a failure. */
    ctl.attempt_pending = true;
    ctl.attempt_deadline = after_ms(err == ESP_OK ? ATTEMPT_TIMEOUT_MS : 1000);
    ESP_LOGI(TAG, "connecting to '%s'%s", p.ssid, ctl.trial ? " (new)" : "");
}

static void on_connected(uint32_t ip)
{
    ctl.ip_pending = false;
    ctl.attempt_pending = false;
    ctl.retry_pending = false;
    ctl.link_up = true;
    ctl.fails = ctl.same_fails = ctl.tried = ctl.laps = 0;

    const bool was_trial = ctl.trial;
    if (was_trial || ctl.cur != 0) {
        /* New network, or a saved one that is not first: make it the first one to try next
           time (flash is written only when the order changes). */
        store_promote(&ctl.active);
        ctl.cur = 0;
    }
    ctl.trial = false;

    wifi_ap_record_t ap;
    const int8_t rssi = esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.state = MY_WIFI_CONNECTED;
    s_st.err   = MY_WIFI_ERR_NONE;
    strlcpy(s_st.ssid, ctl.active.ssid, sizeof(s_st.ssid));
    s_st.ip    = ip;
    s_st.rssi  = rssi;
    if (was_trial) {
        s_st.trial_active = false;
        s_st.trial_done   = true;
        s_st.trial_err    = MY_WIFI_ERR_NONE;
    }
    s_st.seq++;
    xSemaphoreGive(s_lock);

    ctl.rssi_at = after_ms(RSSI_POLL_MS);
    ESP_LOGI(TAG, "connected to '%s' ip=%u.%u.%u.%u rssi=%d", ctl.active.ssid,
             (unsigned)(ip & 0xFF), (unsigned)((ip >> 8) & 0xFF),
             (unsigned)((ip >> 16) & 0xFF), (unsigned)((ip >> 24) & 0xFF), rssi);
}

static void finish_trial(my_wifi_err_t err)
{
    ESP_LOGW(TAG, "could not join '%s' (err %d)", ctl.trial_prof.ssid, err);
    ctl.trial = false;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.trial_active = false;
    s_st.trial_done   = true;
    s_st.trial_err    = err;
    s_st.seq++;
    xSemaphoreGive(s_lock);

    /* Go back to the networks we already know. */
    ctl.cur = 0;
    ctl.same_fails = ctl.tried = 0;
    if (s_store.count) {
        st_set(MY_WIFI_RETRYING, MY_WIFI_ERR_NONE, s_store.p[0].ssid);
        schedule_retry(1000);
    } else {
        st_set(MY_WIFI_NO_CREDENTIALS, MY_WIFI_ERR_NONE, "");
    }
}

static void on_failure(uint8_t reason)
{
    const my_wifi_err_t err = map_reason(reason);

    if (ctl.trial) {
        ctl.trial_attempts++;
        /* A wrong password will not get better by trying again; a missed AP might. */
        if (err == MY_WIFI_ERR_AUTH || ctl.trial_attempts >= TRIAL_MAX_ATTEMPTS) {
            finish_trial(err);
        } else {
            schedule_retry(QUICK_RETRY_MS);
        }
        return;
    }

    const int n = s_store.count;
    if (n == 0) {
        st_set(MY_WIFI_NO_CREDENTIALS, MY_WIFI_ERR_NONE, "");
        return;
    }

    ctl.fails++;
    ctl.same_fails++;
    ctl.tried++;

    /* Reconnect forever. A glitch on the same AP is retried at once; an SSID that is not in
       range (or keeps failing) makes us move on to the next saved network, and after a full
       lap without success we pause, longer each time, before the next lap. */
    const bool next_profile = (err == MY_WIFI_ERR_NO_AP) || ctl.same_fails >= 2;
    uint32_t delay;
    if (!next_profile) {
        delay = QUICK_RETRY_MS;
    } else {
        ctl.cur = (ctl.cur + 1) % n;
        ctl.same_fails = 0;
        if (ctl.tried < n) {
            delay = ROTATE_RETRY_MS;
        } else {
            ctl.tried = 0;
            ctl.laps++;
            delay = 1000u << (ctl.laps - 1 < 3 ? ctl.laps - 1 : 3);
            if (delay > BACKOFF_MAX_MS) delay = BACKOFF_MAX_MS;
        }
    }
    ESP_LOGW(TAG, "'%s' lost/unreachable (reason %u), retry in %u ms", ctl.active.ssid,
             (unsigned)reason, (unsigned)delay);
    st_set(MY_WIFI_RETRYING, err, ctl.active.ssid);
    schedule_retry(delay);
}

static void start_trial(const profile_t *prof)
{
    profile_t p = *prof;
    if (p.pass[0] == '\0') {
        for (int i = 0; i < s_store.count; i++) {
            if (strcmp(s_store.p[i].ssid, p.ssid) == 0) {
                strlcpy(p.pass, s_store.p[i].pass, sizeof(p.pass));
                break;
            }
        }
    }
    ctl.trial = true;
    ctl.trial_prof = p;
    ctl.trial_attempts = 0;
    ctl.retry_pending = false;
    connect_current();
}

/* ------------------------------------------------------------------ */
/*  Scanning                                                            */
/* ------------------------------------------------------------------ */

static void publish_scan(const my_wifi_ap_t *list, size_t n)
{
    if (n > MY_WIFI_SCAN_MAX) n = MY_WIFI_SCAN_MAX;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (n) memcpy(s_scan, list, n * sizeof(s_scan[0]));
    s_scan_n = n;
    s_st.scanning = false;
    s_st.scan_seq++;
    s_st.seq++;
    xSemaphoreGive(s_lock);
}

static void start_scan(void)
{
    if (ctl.scanning) {
        ctl.scan_pending = false;
        return;
    }
    wifi_scan_config_t sc = {0};
    const esp_err_t err = esp_wifi_scan_start(&sc, false);
    if (err == ESP_OK) {
        ctl.scan_pending = false;
        ctl.scanning = true;
        ctl.scan_deadline = after_ms(SCAN_TIMEOUT_MS);
    } else if (++ctl.scan_tries < SCAN_RETRY_MAX) {
        ctl.scan_at = after_ms(SCAN_RETRY_MS);   /* e.g. busy connecting: try again shortly */
    } else {
        ESP_LOGW(TAG, "scan could not start: %s", esp_err_to_name(err));
        ctl.scan_pending = false;
        publish_scan(NULL, 0);
    }
}

static void collect_scan(void)
{
    ctl.scanning = false;

    uint16_t num = 0;
    esp_wifi_scan_get_ap_num(&num);
    if (num > SCAN_RAW_MAX) num = SCAN_RAW_MAX;

    wifi_ap_record_t *recs = num ? calloc(num, sizeof(*recs)) : NULL;
    my_wifi_ap_t *list = calloc(SCAN_RAW_MAX, sizeof(*list));
    size_t n = 0;

    if (recs && list) {
        esp_wifi_scan_get_ap_records(&num, recs);   /* also frees the driver's list */
        for (int i = 0; i < num; i++) {
            const char *ssid = (const char *)recs[i].ssid;
            if (ssid[0] == '\0') continue;   /* hidden network */
            size_t j;
            for (j = 0; j < n; j++) {
                if (strcmp(list[j].ssid, ssid) == 0) break;
            }
            if (j < n) {   /* same SSID on several APs: keep the strongest */
                if (recs[i].rssi > list[j].rssi) {
                    list[j].rssi = recs[i].rssi;
                    list[j].secure = recs[i].authmode != WIFI_AUTH_OPEN;
                }
                continue;
            }
            strlcpy(list[n].ssid, ssid, sizeof(list[n].ssid));
            list[n].rssi = recs[i].rssi;
            list[n].secure = recs[i].authmode != WIFI_AUTH_OPEN;
            n++;
        }
        for (size_t i = 1; i < n; i++) {   /* strongest first */
            my_wifi_ap_t key = list[i];
            size_t j = i;
            while (j > 0 && list[j - 1].rssi < key.rssi) { list[j] = list[j - 1]; j--; }
            list[j] = key;
        }
    } else {
        esp_wifi_clear_ap_list();
    }

    publish_scan(list, n);
    ESP_LOGI(TAG, "scan: %u network(s)", (unsigned)n);
    free(recs);
    free(list);
}

/* ------------------------------------------------------------------ */
/*  Manager task                                                        */
/* ------------------------------------------------------------------ */

static void handle_msg(const msg_t *m)
{
    switch (m->type) {
    case MSG_STA_START:
        ctl.cur = 0;
        connect_current();   /* NO_CREDENTIALS if nothing is saved */
        break;

    case MSG_STA_CONNECTED:
        ctl.link_up = true;
        ctl.attempt_pending = false;
        ctl.ip_pending = true;
        ctl.ip_deadline = after_ms(IP_TIMEOUT_MS);
        break;

    case MSG_GOT_IP:
        on_connected(m->ip);
        break;

    case MSG_STA_DISCONNECTED:
        if (m->reason == WIFI_REASON_ASSOC_LEAVE) break;   /* we asked for it */
        ctl.link_up = false;
        ctl.ip_pending = false;
        ctl.attempt_pending = false;
        on_failure(m->reason);
        break;

    case MSG_SCAN_DONE:
        if (ctl.scanning) collect_scan();   /* scans done by esp_wifi_connect() are not ours */
        break;

    case MSG_CONNECT:
        start_trial(&m->prof);
        break;

    case MSG_SCAN:
        ctl.scan_pending = true;
        ctl.scan_tries = 0;
        ctl.scan_at = xTaskGetTickCount();
        break;
    }
}

static void service_timers(void)
{
    if (ctl.retry_pending && due(ctl.retry_at)) {
        if (ctl.scanning) {
            ctl.retry_at = after_ms(SCAN_RETRY_MS);   /* do not interrupt a scan */
        } else {
            ctl.retry_pending = false;
            connect_current();
        }
    }
    if (ctl.attempt_pending && due(ctl.attempt_deadline)) {
        ESP_LOGW(TAG, "attempt on '%s' timed out", ctl.active.ssid);
        ctl.attempt_pending = false;
        esp_wifi_disconnect();
        ctl.link_up = false;
        on_failure(WIFI_REASON_UNSPECIFIED);
    }
    if (ctl.ip_pending && due(ctl.ip_deadline)) {
        ESP_LOGW(TAG, "no IP from '%s'", ctl.active.ssid);
        ctl.ip_pending = false;
        esp_wifi_disconnect();
        ctl.link_up = false;
        on_failure(WIFI_REASON_UNSPECIFIED);
    }
    if (ctl.scan_pending && due(ctl.scan_at)) {
        start_scan();
    }
    if (ctl.scanning && due(ctl.scan_deadline)) {
        collect_scan();
    }
    if (ctl.link_up && !ctl.ip_pending && due(ctl.rssi_at)) {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            if (abs(ap.rssi - s_st.rssi) >= 4) {
                s_st.rssi = ap.rssi;
                s_st.seq++;
            }
            xSemaphoreGive(s_lock);
        }
        ctl.rssi_at = after_ms(RSSI_POLL_MS);
    }
}

static TickType_t next_wait(void)
{
    const TickType_t now = xTaskGetTickCount();
    int32_t best = INT32_MAX;
#define CONSIDER(active, when)                         \
    do {                                               \
        if (active) {                                  \
            int32_t d = (int32_t)((when) - now);       \
            if (d < 0) d = 0;                          \
            if (d < best) best = d;                    \
        }                                              \
    } while (0)
    CONSIDER(ctl.retry_pending, ctl.retry_at);
    CONSIDER(ctl.attempt_pending, ctl.attempt_deadline);
    CONSIDER(ctl.ip_pending, ctl.ip_deadline);
    CONSIDER(ctl.scan_pending, ctl.scan_at);
    CONSIDER(ctl.scanning, ctl.scan_deadline);
    CONSIDER(ctl.link_up && !ctl.ip_pending, ctl.rssi_at);
#undef CONSIDER
    return best == INT32_MAX ? portMAX_DELAY : (TickType_t)best;
}

static void wifi_task(void *arg)
{
    (void)arg;
    msg_t m;
    for (;;) {
        if (xQueueReceive(s_q, &m, next_wait()) == pdTRUE) handle_msg(&m);
        service_timers();
    }
}

static void event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    msg_t m = {0};

    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_STA_START:        m.type = MSG_STA_START; break;
        case WIFI_EVENT_STA_CONNECTED:    m.type = MSG_STA_CONNECTED; break;
        case WIFI_EVENT_STA_DISCONNECTED:
            m.type = MSG_STA_DISCONNECTED;
            m.reason = ((wifi_event_sta_disconnected_t *)data)->reason;
            break;
        case WIFI_EVENT_SCAN_DONE:        m.type = MSG_SCAN_DONE; break;
        default: return;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        m.type = MSG_GOT_IP;
        m.ip = ((ip_event_got_ip_t *)data)->ip_info.ip.addr;
    } else {
        return;
    }

    if (xQueueSend(s_q, &m, 0) != pdTRUE) ESP_LOGW(TAG, "event queue full, event %d dropped", m.type);
}

/* ------------------------------------------------------------------ */
/*  Public API                                                          */
/* ------------------------------------------------------------------ */

esp_err_t my_wifi_start(void)
{
    if (s_started) return ESP_OK;

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "nvs erase");
        err = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(err, TAG, "nvs init");

    s_q = xQueueCreate(10, sizeof(msg_t));
    SemaphoreHandle_t lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_q && lock, ESP_ERR_NO_MEM, TAG, "alloc");
    s_lock = lock;
    store_load();

    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif");
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;   /* already created is fine */

    esp_netif_t *netif = esp_netif_create_default_wifi_sta();
    ESP_RETURN_ON_FALSE(netif, ESP_FAIL, TAG, "sta netif");
    esp_netif_set_hostname(netif, HOSTNAME);

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init_cfg), TAG, "wifi init");
    /* We keep our own profiles; do not let the driver write its config to flash as well. */
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "storage");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, event_handler, NULL), TAG, "wifi evt");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, event_handler, NULL), TAG, "ip evt");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "mode");
    ESP_RETURN_ON_ERROR(esp_wifi_set_ps(WIFI_PS_MIN_MODEM), TAG, "ps");
    /* 20 MHz is the more robust choice for range / noisy places than the default 40 MHz. */
    ESP_RETURN_ON_ERROR(esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20), TAG, "bw");

    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(wifi_task, "my_wifi", 5120, NULL, 4, NULL, 0) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "task");
    s_started = true;
    /* Provisional until MSG_STA_START: do not claim "no credentials" when some are saved. */
    if (s_store.count) st_set(MY_WIFI_CONNECTING, MY_WIFI_ERR_NONE, s_store.p[0].ssid);
    else st_set(MY_WIFI_NO_CREDENTIALS, MY_WIFI_ERR_NONE, "");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "wifi start");
    return ESP_OK;
}

esp_err_t my_wifi_scan(void)
{
    if (!s_started) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.scanning = true;
    s_st.seq++;
    xSemaphoreGive(s_lock);

    msg_t m = {.type = MSG_SCAN};
    return xQueueSend(s_q, &m, pdMS_TO_TICKS(100)) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t my_wifi_connect(const char *ssid, const char *pass)
{
    if (!s_started) return ESP_ERR_INVALID_STATE;
    if (!ssid || !ssid[0] || strlen(ssid) > 32) return ESP_ERR_INVALID_ARG;
    if (!pass) pass = "";
    if (strlen(pass) > 64) return ESP_ERR_INVALID_ARG;

    msg_t m = {.type = MSG_CONNECT};
    strlcpy(m.prof.ssid, ssid, sizeof(m.prof.ssid));
    strlcpy(m.prof.pass, pass, sizeof(m.prof.pass));

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.trial_active = true;
    s_st.trial_done   = false;
    s_st.trial_err    = MY_WIFI_ERR_NONE;
    s_st.seq++;
    xSemaphoreGive(s_lock);

    if (xQueueSend(s_q, &m, pdMS_TO_TICKS(100)) != pdTRUE) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.trial_active = false;
        s_st.seq++;
        xSemaphoreGive(s_lock);
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}
