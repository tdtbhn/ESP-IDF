/* ota_handler.h - Authenticated HTTPS firmware OTA (esp_https_ota based).
 *
 * Dedicated OTA module so callers (agent, AT server, ...) only need one call:
 *   OTA_Https_Start(url, file_name, timeout_ms);
 *
 * The request carries the same two security headers as the voice-file
 * download path (http_download.c):
 *   uid    = device serial number (app_device_sn())
 *   apikey = base64(AES-256-ECB(uid, key derived from uid))  -> crt_APIKey()
 */
#ifndef __OTA_HANDLER_H__
#define __OTA_HANDLER_H__

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Default per-read HTTP timeout used by callers that have no specific value */
#define OTA_HANDLER_DEFAULT_TIMEOUT_MS 30000

/* Skip flashing when the server image reports the same app version string
 * as the running firmware (prevents reflash/reboot loops). Set to 0 to
 * always flash whatever the server sends. */
#define OTA_HANDLER_SKIP_SAME_VERSION 1

/* Start a firmware OTA in a background task.
 *
 * url       : full download URL, or base URL when file_name is provided
 * file_name : optional binary name appended to url ("/" is inserted as
 *             needed). Pass NULL or "" when url is already complete.
 * timeout_ms: HTTP receive timeout for the transfer (per read, not total).
 *             <= 0 falls back to OTA_HANDLER_DEFAULT_TIMEOUT_MS.
 *
 * Returns ESP_OK once the OTA task has been queued:
 *   ESP_ERR_INVALID_ARG   bad/too long URL, or device SN not available
 *   ESP_ERR_INVALID_STATE an OTA is already running
 *   ESP_ERR_NO_MEM        allocation/task creation failed
 *
 * Voice prompts (blocking): NO26 when the OTA starts, NO27 on success,
 * NO28 on failure. The device reboots in BOTH outcomes: on success into
 * the newly flashed app slot, on failure back into the untouched running
 * firmware.
 */
esp_err_t OTA_Https_Start(const char *url, const char *file_name, int timeout_ms);

/* Invoked from the OTA task once the outcome is known, BEFORE the device
 * reboots. success=true means the new image was flashed and boot partition
 * switched; err carries the failure reason otherwise. The callback must not
 * block for long (the reboot follows right after the result prompt). */
typedef void (*OTA_Https_ResultCb)(bool success, esp_err_t err);

/* 
 * Register (or clear with NULL) the result callback. Call before
 * OTA_Https_Start(); the registration survives until overwritten. 
 */
void OTA_Https_SetResultCallback(OTA_Https_ResultCb cb);

/* True while a firmware OTA download/flash is in progress. */
bool OTA_Https_IsRunning(void);

#ifdef __cplusplus
}
#endif

#endif /* __OTA_HANDLER_H__ */
