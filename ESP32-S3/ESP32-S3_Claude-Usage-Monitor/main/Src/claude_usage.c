#include "claude_usage.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "nvs.h"

#include "app_time.h"
#include "my_wifi.h"

#include "claude_config.h"      /* always present: bridge URL */
#if __has_include("claude_secrets.h")
#include "claude_secrets.h"     /* optional, git-ignored: OAuth tokens for the direct mode */
#endif
#ifndef CLAUDE_ACCESS_TOKEN
#define CLAUDE_ACCESS_TOKEN  ""
#endif
#ifndef CLAUDE_REFRESH_TOKEN
#define CLAUDE_REFRESH_TOKEN ""
#endif
#ifndef CLAUDE_EXPIRES_AT_MS
#define CLAUDE_EXPIRES_AT_MS 0LL
#endif
#ifndef CLAUDE_PLAN
#define CLAUDE_PLAN          ""
#endif
#ifndef CLAUDE_BRIDGE_URL
#define CLAUDE_BRIDGE_URL    ""
#endif
#define USE_BRIDGE  (sizeof(CLAUDE_BRIDGE_URL) > 1)

static const char *TAG = "claude";

#define USAGE_URL       "https://api.anthropic.com/api/oauth/usage"
#define TOKEN_URL       "https://platform.claude.com/v1/oauth/token"
#define OAUTH_CLIENT_ID "9d1c250a-e61b-44d9-88ed-5944d1962f5e"   /* Claude Code's public client id */
#define BETA_HEADER     "oauth-2025-04-20"
#define USER_AGENT      "ESP32-Claude-Usage-Monitor/1.0"

/* Set to 0 to never call the token endpoint: the device then stops working when the access
   token expires (about 8 h) and you must re-seed it. */
#ifndef CLAUDE_AUTO_REFRESH
#define CLAUDE_AUTO_REFRESH 1
#endif

#define POLL_OK_S           (USE_BRIDGE ? 30 : 120)   /* between successful polls (the bridge caches upstream) */
#define POLL_RATE_LIMIT_S   300
#define POLL_AUTH_S         600
#define POLL_NET_MIN_S      15
#define POLL_NET_MAX_S      120
#define MIN_GAP_S           30      /* never hit the server more often than this, even if Wi-Fi flaps */
#define REFRESH_MARGIN_MS   (5 * 60 * 1000)
#define HTTP_TIMEOUT_MS     12000
#define BODY_MAX            4096
#define TOKEN_MAX           384

#define NVS_NS  "claude"

/* ------------------------------------------------------------------ */
/*  Tokens                                                              */
/* ------------------------------------------------------------------ */

static struct {
    char    access[TOKEN_MAX];
    char    refresh[TOKEN_MAX];
    int64_t expires_ms;           /* 0 = unknown */
} s_tok;

static SemaphoreHandle_t s_lock;
static claude_usage_t    s_usage;

static void tokens_save(const char *seed)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, "access", s_tok.access);
    nvs_set_str(h, "refresh", s_tok.refresh);
    nvs_set_i64(h, "exp", s_tok.expires_ms);
    if (seed) nvs_set_str(h, "seed", seed);
    if (nvs_commit(h) != ESP_OK) ESP_LOGE(TAG, "saving tokens failed");
    nvs_close(h);
}

static void tokens_load(void)
{
    char seed[TOKEN_MAX] = "";
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t n = sizeof(s_tok.access);
        if (nvs_get_str(h, "access", s_tok.access, &n) != ESP_OK) s_tok.access[0] = '\0';
        n = sizeof(s_tok.refresh);
        if (nvs_get_str(h, "refresh", s_tok.refresh, &n) != ESP_OK) s_tok.refresh[0] = '\0';
        if (nvs_get_i64(h, "exp", &s_tok.expires_ms) != ESP_OK) s_tok.expires_ms = 0;
        n = sizeof(seed);
        if (nvs_get_str(h, "seed", seed, &n) != ESP_OK) seed[0] = '\0';
        nvs_close(h);
    }

    /* claude_secrets.h wins whenever it carries a different login than the one seeded before. */
    const char *hdr_id = CLAUDE_REFRESH_TOKEN[0] ? CLAUDE_REFRESH_TOKEN : CLAUDE_ACCESS_TOKEN;
    if (hdr_id[0] && strcmp(hdr_id, seed) != 0 && strlen(CLAUDE_ACCESS_TOKEN) < TOKEN_MAX &&
        strlen(CLAUDE_REFRESH_TOKEN) < TOKEN_MAX && strlen(hdr_id) < TOKEN_MAX) {
        strlcpy(s_tok.access, CLAUDE_ACCESS_TOKEN, sizeof(s_tok.access));
        strlcpy(s_tok.refresh, CLAUDE_REFRESH_TOKEN, sizeof(s_tok.refresh));
        s_tok.expires_ms = CLAUDE_EXPIRES_AT_MS;
        tokens_save(hdr_id);
        ESP_LOGI(TAG, "tokens seeded from claude_secrets.h");
    }
}

/* ------------------------------------------------------------------ */
/*  HTTP                                                                */
/* ------------------------------------------------------------------ */

typedef struct {
    char  *buf;
    size_t len;
} body_t;

static esp_err_t http_evt(esp_http_client_event_t *e)
{
    body_t *b = e->user_data;
    if (e->event_id == HTTP_EVENT_ON_DATA && b && b->buf) {
        size_t n = (size_t)e->data_len;
        if (b->len + n > BODY_MAX - 1) n = BODY_MAX - 1 - b->len;   /* keep what fits */
        memcpy(b->buf + b->len, e->data, n);
        b->len += n;
        b->buf[b->len] = '\0';
    }
    return ESP_OK;
}

/* Returns the HTTP status, or -1 if the request did not complete. */
static int http_do(const char *url, esp_http_client_method_t method, const char *bearer,
                   const char *json_body, body_t *out)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .method = method,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = http_evt,
        .user_data = out,
        .buffer_size = 1536,
        .buffer_size_tx = 1536,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return -1;

    esp_http_client_set_header(c, "Accept", "application/json");
    esp_http_client_set_header(c, "User-Agent", USER_AGENT);
    if (bearer) {
        char auth[TOKEN_MAX + 16];
        snprintf(auth, sizeof(auth), "Bearer %s", bearer);
        esp_http_client_set_header(c, "Authorization", auth);
        esp_http_client_set_header(c, "anthropic-beta", BETA_HEADER);
    }
    if (json_body) {
        esp_http_client_set_header(c, "Content-Type", "application/json");
        esp_http_client_set_post_field(c, json_body, (int)strlen(json_body));
    }

    const esp_err_t err = esp_http_client_perform(c);
    const int status = err == ESP_OK ? esp_http_client_get_status_code(c) : -1;
    if (err != ESP_OK) ESP_LOGW(TAG, "%s: %s", url, esp_err_to_name(err));
    esp_http_client_cleanup(c);
    return status;
}

/* ------------------------------------------------------------------ */
/*  Token refresh                                                       */
/* ------------------------------------------------------------------ */

static bool refresh_tokens(void)
{
#if CLAUDE_AUTO_REFRESH
    if (!s_tok.refresh[0]) return false;

    char *buf = calloc(1, BODY_MAX);
    char *req = malloc(TOKEN_MAX + 160);
    if (!buf || !req) { free(buf); free(req); return false; }
    snprintf(req, TOKEN_MAX + 160,
             "{\"grant_type\":\"refresh_token\",\"refresh_token\":\"%s\",\"client_id\":\"%s\"}",
             s_tok.refresh, OAUTH_CLIENT_ID);

    body_t body = {.buf = buf};
    const int status = http_do(TOKEN_URL, HTTP_METHOD_POST, NULL, req, &body);
    bool ok = false;
    if (status == 200) {
        cJSON *root = cJSON_Parse(buf);
        const cJSON *at = cJSON_GetObjectItemCaseSensitive(root, "access_token");
        const cJSON *rt = cJSON_GetObjectItemCaseSensitive(root, "refresh_token");
        const cJSON *ex = cJSON_GetObjectItemCaseSensitive(root, "expires_in");
        if (cJSON_IsString(at) && strlen(at->valuestring) < TOKEN_MAX) {
            strlcpy(s_tok.access, at->valuestring, sizeof(s_tok.access));
            /* The server may rotate the refresh token: the old one is then dead, store the new one now. */
            if (cJSON_IsString(rt) && strlen(rt->valuestring) < TOKEN_MAX)
                strlcpy(s_tok.refresh, rt->valuestring, sizeof(s_tok.refresh));
            s_tok.expires_ms = cJSON_IsNumber(ex) ? app_time_now() * 1000 + (int64_t)ex->valuedouble * 1000 : 0;
            tokens_save(NULL);
            ok = true;
            ESP_LOGI(TAG, "token refreshed");
        }
        cJSON_Delete(root);
    } else {
        ESP_LOGW(TAG, "token refresh failed: HTTP %d", status);
    }
    free(buf);
    free(req);
    return ok;
#else
    return false;
#endif
}

/* ------------------------------------------------------------------ */
/*  Usage                                                               */
/* ------------------------------------------------------------------ */

/* "five_hour": {"utilization": 35.0, "resets_at": "2026-...Z"}  (either may be null) */
static void read_window(const cJSON *w, float *pct, int64_t *reset)
{
    *pct = 0;
    *reset = 0;
    if (!cJSON_IsObject(w)) return;
    const cJSON *u = cJSON_GetObjectItemCaseSensitive(w, "utilization");
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(w, "resets_at");
    if (cJSON_IsNumber(u)) {
        float v = (float)u->valuedouble;
        *pct = v < 0 ? 0 : (v > 100 ? 100 : v);
    }
    if (cJSON_IsString(r)) *reset = app_time_parse_iso8601(r->valuestring);
}

static void plan_from_tier(const char *tier, char *out, size_t n)
{
    static const char *const names[] = {"max", "pro", "team", "enterprise", "free"};
    char low[48];
    size_t i = 0;
    for (; tier[i] && i < sizeof(low) - 1; i++) low[i] = (char)tolower((unsigned char)tier[i]);
    low[i] = '\0';
    for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); k++) {
        if (strstr(low, names[k])) {
            for (i = 0; names[k][i] && i < n - 1; i++) out[i] = (char)toupper((unsigned char)names[k][i]);
            out[i] = '\0';
            return;
        }
    }
}

static void publish(claude_err_t err, const cJSON *root)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_usage.err = err;
    if (root) {
        /* A key that is present but null means "no active window" (0 %); an absent key means unknown. */
        if (cJSON_HasObjectItem(root, "five_hour") || cJSON_HasObjectItem(root, "seven_day")) {
            read_window(cJSON_GetObjectItemCaseSensitive(root, "five_hour"), &s_usage.five_pct, &s_usage.five_reset);
            read_window(cJSON_GetObjectItemCaseSensitive(root, "seven_day"), &s_usage.week_pct, &s_usage.week_reset);
            s_usage.has_limits = true;
        }
        const cJSON *tier = cJSON_GetObjectItemCaseSensitive(root, "rate_limit_tier");
        if (!cJSON_IsString(tier)) tier = cJSON_GetObjectItemCaseSensitive(root, "plan");
        if (cJSON_IsString(tier)) plan_from_tier(tier->valuestring, s_usage.plan, sizeof(s_usage.plan));

        /* Bridge only: tokens summed from the PC's Claude Code logs. */
        const cJSON *today = cJSON_GetObjectItemCaseSensitive(root, "today");
        const cJSON *hours = cJSON_GetObjectItemCaseSensitive(root, "hours");
        if (cJSON_IsObject(today)) {
            const cJSON *t = cJSON_GetObjectItemCaseSensitive(today, "tokens");
            const cJSON *m = cJSON_GetObjectItemCaseSensitive(today, "messages");
            s_usage.today_tokens = cJSON_IsNumber(t) ? (int64_t)t->valuedouble : 0;
            s_usage.today_msgs = cJSON_IsNumber(m) ? (uint32_t)m->valuedouble : 0;
            memset(s_usage.hours, 0, sizeof(s_usage.hours));
            int i = 0;
            const cJSON *h;
            cJSON_ArrayForEach(h, hours) {
                if (i < 24 && cJSON_IsNumber(h)) s_usage.hours[i] = (uint32_t)h->valuedouble;
                i++;
            }
            s_usage.has_today = true;
        }
        s_usage.has_data = s_usage.has_limits || s_usage.has_today;
        s_usage.fetched_at = app_time_now();
        ESP_LOGI(TAG, "5h %.1f%% (reset %lld)  7d %.1f%% (reset %lld)  today %lld tokens / %u msgs",
                 s_usage.five_pct, (long long)s_usage.five_reset, s_usage.week_pct,
                 (long long)s_usage.week_reset, (long long)s_usage.today_tokens,
                 (unsigned)s_usage.today_msgs);
    }
    s_usage.seq++;
    xSemaphoreGive(s_lock);
}

/* Bridge: plain HTTP on the LAN, no secret on this device. */
static claude_err_t fetch_bridge(void)
{
    char *buf = calloc(1, BODY_MAX);
    if (!buf) return CLAUDE_NET;
    body_t body = {.buf = buf};

    const int status = http_do(CLAUDE_BRIDGE_URL, HTTP_METHOD_GET, NULL, NULL, &body);
    claude_err_t result = CLAUDE_NET;
    if (status == 200) {
        cJSON *root = cJSON_Parse(buf);
        if (cJSON_IsObject(root)) {
            /* The bridge is up but Anthropic refused it (e.g. expired token): show what we have. */
            const cJSON *uerr = cJSON_GetObjectItemCaseSensitive(root, "usage_error");
            result = cJSON_IsString(uerr) ? CLAUDE_AUTH : CLAUDE_OK;
            if (result == CLAUDE_AUTH) ESP_LOGW(TAG, "bridge: %s", uerr->valuestring);
            publish(result, root);
        } else {
            ESP_LOGW(TAG, "unexpected bridge body: %.120s", buf);
            result = CLAUDE_PARSE;
        }
        cJSON_Delete(root);
    } else {
        ESP_LOGW(TAG, "bridge %s: HTTP %d", CLAUDE_BRIDGE_URL, status);
    }
    free(buf);
    return result;
}

static claude_err_t fetch_once(void)
{
    if (USE_BRIDGE) return fetch_bridge();
    if (!s_tok.access[0] && !s_tok.refresh[0]) return CLAUDE_NO_TOKEN;

    /* Refresh ahead of expiry so the request below normally succeeds first time. */
    bool refreshed = false;
    if (s_tok.refresh[0] && (!s_tok.access[0] ||
                             (s_tok.expires_ms && app_time_now() * 1000 + REFRESH_MARGIN_MS >= s_tok.expires_ms))) {
        refreshed = refresh_tokens();
        if (!refreshed && !s_tok.access[0]) return CLAUDE_AUTH;
    }

    char *buf = calloc(1, BODY_MAX);
    if (!buf) return CLAUDE_NET;
    body_t body = {.buf = buf};

    int status = http_do(USAGE_URL, HTTP_METHOD_GET, s_tok.access, NULL, &body);
    if (status == 401 && !refreshed && refresh_tokens()) {
        body.len = 0;
        buf[0] = '\0';
        status = http_do(USAGE_URL, HTTP_METHOD_GET, s_tok.access, NULL, &body);
    }

    claude_err_t result;
    if (status == 200) {
        cJSON *root = cJSON_Parse(buf);
        if (cJSON_IsObject(root)) {
            publish(CLAUDE_OK, root);
            result = CLAUDE_OK;
        } else {
            ESP_LOGW(TAG, "unexpected body: %.120s", buf);
            result = CLAUDE_PARSE;
        }
        cJSON_Delete(root);
    } else if (status == 401 || status == 403) {
        ESP_LOGW(TAG, "usage request refused: HTTP %d %.120s", status, buf);
        result = CLAUDE_AUTH;
    } else if (status == 429) {
        result = CLAUDE_RATE_LIMIT;
    } else {
        ESP_LOGW(TAG, "usage request failed: HTTP %d", status);
        result = CLAUDE_NET;
    }
    free(buf);
    return result;
}

static void usage_task(void *arg)
{
    (void)arg;
    char ssid[33] = "";
    uint32_t net_fails = 0;
    TickType_t last_try = 0;
    bool tried = false;

    for (;;) {
        my_wifi_status_t w;
        my_wifi_get_status(&w);
        if (w.state != MY_WIFI_CONNECTED || !app_time_valid()) {   /* no link, or TLS cannot check certificates yet */
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        if (tried && xTaskGetTickCount() - last_try < pdMS_TO_TICKS(MIN_GAP_S * 1000)) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        strlcpy(ssid, w.ssid, sizeof(ssid));

        const claude_err_t err = fetch_once();
        last_try = xTaskGetTickCount();
        tried = true;
        if (err != CLAUDE_OK) publish(err, NULL);

        uint32_t wait_s;
        switch (err) {
        case CLAUDE_OK:         net_fails = 0; wait_s = POLL_OK_S; break;
        case CLAUDE_RATE_LIMIT: wait_s = POLL_RATE_LIMIT_S; break;
        case CLAUDE_AUTH:
        case CLAUDE_NO_TOKEN:   wait_s = USE_BRIDGE ? POLL_OK_S : POLL_AUTH_S; break;
        default:
            wait_s = POLL_NET_MIN_S << (net_fails < 3 ? net_fails : 3);
            if (wait_s > POLL_NET_MAX_S) wait_s = POLL_NET_MAX_S;
            net_fails++;
            break;
        }

        /* Sleep, but wake early when the board joined another network: poll there at once. */
        for (uint32_t s = 0; s < wait_s; s++) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            my_wifi_get_status(&w);
            if (w.state == MY_WIFI_CONNECTED && strcmp(w.ssid, ssid) != 0) break;
        }
    }
}

/* ------------------------------------------------------------------ */
/*  Public API                                                          */
/* ------------------------------------------------------------------ */

void claude_usage_get(claude_usage_t *out)
{
    if (!out) return;
    if (!s_lock) {
        memset(out, 0, sizeof(*out));
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_usage;
    xSemaphoreGive(s_lock);
}

void claude_usage_start(void)
{
    if (s_lock) return;
    s_lock = xSemaphoreCreateMutex();
    configASSERT(s_lock);

    strlcpy(s_usage.plan, CLAUDE_PLAN, sizeof(s_usage.plan));
    if (USE_BRIDGE) {
        ESP_LOGI(TAG, "source: bridge %s", CLAUDE_BRIDGE_URL);
    } else {
        tokens_load();
        if (!s_tok.access[0] && !s_tok.refresh[0]) {
            ESP_LOGW(TAG, "no Claude source: set CLAUDE_BRIDGE_URL in claude_config.h (or tokens in claude_secrets.h)");
            s_usage.err = CLAUDE_NO_TOKEN;
        }
    }

    /* TLS handshake runs on this stack. */
    xTaskCreatePinnedToCore(usage_task, "claude_usage", 10240, NULL, 3, NULL, 0);
}
