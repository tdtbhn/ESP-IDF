/*
 * Wall-clock time: SNTP over the Wi-Fi link + local time zone.
 * Needed for the clock, the "Reset in ..." texts and for TLS certificate validation.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* POSIX TZ string used by localtime(). "<+07>-7" = UTC+7 without DST (Vietnam).
   Examples: "CET-1CEST,M3.5.0,M10.5.0/3" (Central Europe), "JST-9", "EST5EDT,M3.2.0,M11.1.0". */
#ifndef APP_TIMEZONE
#define APP_TIMEZONE "<+07>-7"
#endif

   /** @brief Sets the time zone and starts SNTP. Call after my_wifi_start(); it re-syncs on every new IP. */
   void app_time_start(void);

   /** @brief True once the clock has been set by SNTP (before that time() is near 1970). */
   bool app_time_valid(void);

   /** @brief Current UTC time in seconds since the Unix epoch. */
   int64_t app_time_now(void);

   /** @brief Parses "2026-10-17T15:30:00.123456+00:00" / "...Z" into UTC epoch seconds; 0 on error. */
   int64_t app_time_parse_iso8601(const char *s);

#ifdef __cplusplus
}
#endif
