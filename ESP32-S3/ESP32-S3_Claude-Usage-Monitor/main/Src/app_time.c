#include "app_time.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"

static const char *TAG = "app_time";

/* Anything before 2024-01-01 means the RTC was never set (it starts at 1970 after a power cycle). */
#define MIN_VALID_EPOCH 1704067200

static void time_synced_cb(struct timeval *tv)
{
    ESP_LOGI(TAG, "time synced: %lld", (long long)tv->tv_sec);
}

/* A new network (the board was moved) may have different NTP reachability: ask again at once
   instead of waiting for the next hourly poll. */
static void ip_event_cb(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    (void)id;
    (void)data;
    esp_netif_sntp_start();
}

void app_time_start(void)
{
    setenv("TZ", APP_TIMEZONE, 1);
    tzset();

    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(
        3, ESP_SNTP_SERVER_LIST("pool.ntp.org", "time.google.com", "time.cloudflare.com"));
    cfg.wait_for_sync = false; /* nobody blocks on it; callers poll app_time_valid() */
    cfg.sync_cb = time_synced_cb;

    esp_err_t err = esp_netif_sntp_init(&cfg);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "SNTP init failed: %s", esp_err_to_name(err));
        return;
    }
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, ip_event_cb, NULL));
}

bool app_time_valid(void)
{
    return time(NULL) >= MIN_VALID_EPOCH;
}

int64_t app_time_now(void)
{
    return (int64_t)time(NULL);
}

/* Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant's algorithm). */
static int64_t days_from_civil(int y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

int64_t app_time_parse_iso8601(const char *s)
{
    int Y, M, D, h, m, sec;
    int n = 0;
    if (!s || sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d%n", &Y, &M, &D, &h, &m, &sec, &n) != 6 || n == 0)
        return 0;
    if (M < 1 || M > 12 || D < 1 || D > 31 || h > 23 || m > 59 || sec > 60)
        return 0;

    const char *p = s + n;
    if (*p == '.')
    { /* fractional seconds: ignored */
        p++;
        while (*p >= '0' && *p <= '9')
            p++;
    }
    int64_t off = 0; /* seconds to subtract to get UTC */
    if (*p == '+' || *p == '-')
    {
        int oh = 0, om = 0;
        if (sscanf(p + 1, "%2d:%2d", &oh, &om) < 1)
            sscanf(p + 1, "%2d%2d", &oh, &om);
        off = (oh * 3600 + om * 60) * (*p == '-' ? -1 : 1);
    }
    return days_from_civil(Y, (unsigned)M, (unsigned)D) * 86400 + h * 3600 + m * 60 + sec - off;
}
