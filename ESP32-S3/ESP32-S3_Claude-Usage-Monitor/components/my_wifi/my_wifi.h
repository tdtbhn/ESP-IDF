/*
 * Wi-Fi manager (station) for the Claude usage monitor.
 *
 *  - Up to MY_WIFI_MAX_PROFILES networks are kept in NVS, most recently used first.
 *  - After boot, or whenever the link drops, it reconnects on its own and never gives up:
 *    it walks the saved networks and backs off between laps, so after the board is carried
 *    to another place it joins whichever saved network is in range.
 *  - my_wifi_connect() tries a new network on behalf of the UI; it is only saved once it got
 *    an IP, so a typo in the password never overwrites a working profile.
 *
 * Everything is asynchronous. Other tasks (the LVGL task) poll my_wifi_get_status(); compare
 * `seq` with the last value you saw to know if anything changed.
 */
#ifndef __MY_WIFI_H__
#define __MY_WIFI_H__

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MY_WIFI_MAX_PROFILES 5   /* saved networks */
#define MY_WIFI_SCAN_MAX     16  /* entries kept from one scan */

typedef enum {
    MY_WIFI_INIT = 0,            /* my_wifi_start() has not finished yet */
    MY_WIFI_NO_CREDENTIALS,      /* nothing saved: needs provisioning */
    MY_WIFI_CONNECTING,
    MY_WIFI_CONNECTED,           /* has an IP */
    MY_WIFI_RETRYING,            /* link lost / network not in range: retrying forever */
} my_wifi_state_t;

typedef enum {
    MY_WIFI_ERR_NONE = 0,
    MY_WIFI_ERR_AUTH,            /* wrong password / handshake failed */
    MY_WIFI_ERR_NO_AP,           /* SSID not seen */
    MY_WIFI_ERR_OTHER,
} my_wifi_err_t;

typedef struct {
    my_wifi_state_t state;
    my_wifi_err_t   err;         /* why the last attempt failed (RETRYING) */
    char            ssid[33];    /* network being tried / joined */
    int8_t          rssi;        /* dBm, valid when CONNECTED */
    uint32_t        ip;          /* IPv4, network byte order, 0 if none */
    uint32_t        seq;         /* bumped on every change of this struct */

    /* Result of the last my_wifi_connect() */
    bool            trial_active;
    bool            trial_done;
    my_wifi_err_t   trial_err;   /* MY_WIFI_ERR_NONE + trial_done = joined and saved */

    /* Scan */
    bool            scanning;
    uint32_t        scan_seq;    /* bumped when new results are available */
} my_wifi_status_t;

typedef struct {
    char   ssid[33];
    int8_t rssi;
    bool   secure;
} my_wifi_ap_t;

/** @brief Init NVS, netif and Wi-Fi, load saved networks and start connecting. Call once. */
esp_err_t my_wifi_start(void);

/** @brief Snapshot of the current state. Safe to call from any task, also before my_wifi_start(). */
void my_wifi_get_status(my_wifi_status_t *out);

/** @brief Start an async scan; poll status.scanning / status.scan_seq. */
esp_err_t my_wifi_scan(void);

/** @brief Copy the last scan (strongest first, one entry per SSID). Returns the entry count. */
size_t my_wifi_get_scan_results(my_wifi_ap_t *out, size_t max);

/**
 * @brief Try to join a network. Async: poll status.trial_active / trial_done / trial_err.
 * @param pass password, "" for an open network. If empty and `ssid` is already saved, the
 *             saved password is used.
 */
esp_err_t my_wifi_connect(const char *ssid, const char *pass);

/** @brief True if a profile for this SSID is stored. */
bool my_wifi_is_saved(const char *ssid);

#ifdef __cplusplus
}
#endif

#endif
