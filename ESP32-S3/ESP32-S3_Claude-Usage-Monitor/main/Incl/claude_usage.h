/*
 * Claude usage fetcher. Two sources, chosen at build time by claude_secrets.h:
 *
 *  1. Bridge (recommended): CLAUDE_BRIDGE_URL = "http://<pc>:8787/usage". tools/claude_bridge.py on
 *     the PC reads the Claude Code login and logs and serves the 5-hour / 7-day limits plus
 *     today's tokens per hour. No secret is stored on the device.
 *  2. Direct (CLAUDE_BRIDGE_URL empty): GET https://api.anthropic.com/api/oauth/usage with the
 *     Claude Code OAuth token kept in NVS (seeded from claude_secrets.h, refreshed by the device,
 *     which can log Claude Code out on the PC). Limits only, no token counts.
 *
 * It only polls while Wi-Fi is up and the clock is set. The usage endpoint is undocumented by
 * Anthropic and may change or rate-limit (HTTP 429).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    typedef enum
    {
        CLAUDE_OK = 0,
        CLAUDE_NO_TOKEN,   /* nothing in NVS and no claude_secrets.h */
        CLAUDE_AUTH,       /* token rejected and could not be refreshed */
        CLAUDE_RATE_LIMIT, /* HTTP 429 */
        CLAUDE_NET,        /* connection / TLS / HTTP error */
        CLAUDE_PARSE,      /* unexpected JSON */
    } claude_err_t;

    typedef struct
    {
        claude_err_t err;   /* outcome of the most recent attempt */
        bool has_data;      /* at least one successful fetch since boot */
        bool has_limits;    /* five_pct / week_pct are valid */
        float five_pct;     /* 5-hour session, 0..100 */
        float week_pct;     /* 7-day limit, 0..100 */
        int64_t five_reset; /* UTC epoch seconds, 0 = unknown / no active window */
        int64_t week_reset;
        bool has_today; /* bridge only: token counts from the PC's Claude Code logs */
        int64_t today_tokens;
        uint32_t today_msgs;
        uint32_t hours[24]; /* tokens per local hour of today */
        int64_t fetched_at; /* UTC epoch seconds of the last success */
        char plan[12];      /* "MAX", "PRO", ... or "" */
        uint32_t seq;       /* bumped on every change */
    } claude_usage_t;

    /** @brief Loads the tokens and starts the polling task. Call after my_wifi_start() / app_time_start(). */
    void claude_usage_start(void);

    /** @brief Snapshot of the latest result; safe from any task. */
    void claude_usage_get(claude_usage_t *out);

#ifdef __cplusplus
}
#endif
