/* http_download.h - HTTP and download helpers extracted from customer MQTT handler */
#ifndef __HTTP_DOWNLOAD_H__
#define __HTTP_DOWNLOAD_H__

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

typedef struct
{
	char device_id[128];
	char device_name[128];
	char accessToken[1024];
} connected_inf;

#define DEVICE_REQUEST_TIMEOUT_MS 15000
#define DEVICE_REQUEST_WAIT_TIMEOUT_MS 20000
#define DEVICE_REQUEST_WAIT_POLL_MS 100
#define DEVICE_REQUEST_APIKEY "$2a$10$3RxxKElZKg2wcTtSfHOMMuBRps.7GzNUDzb0LnrxxJsAkKxgzxSO."
#define CUSTOMER_DEFAULT_PATH "/spiffs"

#define ENV_DEV 1

#if ENV_DEV
	#define DEVICE_REQUEST_BASE_URL "https://api-oneretail-dev.vnpt-technology.vn/api/virtual-devices/device-request?uid="
	#define DEVICE_REQUEST_SNI_HOST "api-oneretail-dev.vnpt-technology.vn"
#else

	#define DEVICE_REQUEST_BASE_URL "https://apioneretail.vnpt-technology.vn:9443/api/virtual-devices/device-request?uid=" // production url
	#define DEVICE_REQUEST_SNI_HOST "apioneretail.vnpt-technology.vn"

#endif

extern char app_name[64];

//ThangDH
extern const char BASE_SECRET_KEY[];
#define BLOCK_SIZE 16

// Connection reuse behavior: 1 = keep-alive, 0 = close after request
#define HTTP_CONNECTION_KEEP_ALIVE   1

// Optional User-Agent sent with requests
#define HTTP_USER_AGENT              "OneRetailPaymentSpeaker/1.0"

// Per-read socket timeout for Https_Download() background downloads
#define HTTP_DOWNLOAD_DEFAULT_TIMEOUT_MS  30000
#define HTTP_DOWNLOAD_RES_OTA_TIMEOUT_MS  90000

#define HTTP_DOWNLOAD_MAX_ATTEMPTS        3
#define HTTP_DOWNLOAD_RETRY_BASE_DELAY_MS 2000
#define HTTP_DOWNLOAD_MIN_FREE_BLOCK      18432
#define HTTP_DOWNLOAD_HEAP_WAIT_MS        5000
#define HTTP_DOWNLOAD_HEAP_POLL_MS        250

typedef enum {
	HTTP_DOWNLOAD_TYPE_FW_OTA = 0,
	HTTP_DOWNLOAD_TYPE_DFOTA,
	HTTP_DOWNLOAD_TYPE_WIFI_FW_OTA,
	HTTP_DOWNLOAD_TYPE_RES_OTA,
	HTTP_DOWNLOAD_TYPE_FILE,
} http_download_type_t;

typedef void (*http_download_done_cb_t)(const char *save_path,
                                        http_download_type_t type,
                                        bool success,
                                        void *user_ctx);

/* Compute MD5 of a file and write hex string (32 chars + NUL) into md5_out33.
 * Returns 0 on success, -1 on invalid input, -2 on open/read error. */
int template_calc_file_md5(const char *path, char *md5_out33);

/* Retrieve device info by SN (blocking HTTP GET). Writes result into *out
 * (zeroed on failure) and returns true only on a fully validated success. */
bool Https_Get_DeviceRequest(const char *sn_device, connected_inf *out);

/* Download the customer_app.bin from the hardcoded OTA URL and save to dest_path.
 * If dest_path is NULL or empty, defaults to CUSTOMER_DEFAULT_PATH.
 * Returns 0 once the download has been queued (started as a background task),
 * negative on error.
 */
int Https_Download_CustomerAppBin(const char *url, const char *dest_path);
/* Download a zip file from server via HTTP.
 * If `dest_path` is a short bank code (e.g. "MSB" or "BIDV"), the function
 * will build the destination path as `/spiffs/config/voice_<BANK>.zip`.
 * If `dest_path` contains a path separator or file extension, it is treated
 * as a full path and used directly. If `dest_path` is NULL, default is used.
 */
int Https_Download_ZipFile(const char *url, const char *Bank_Name);

/* Same as Https_Download_ZipFile() but reports the outcome through `done_cb`
 * once the background download finishes (success or definitive failure). */
int Https_Download_ZipFileWithResult(const char *url, const char *Bank_Name,
                                     http_download_done_cb_t done_cb, void *user_ctx);

/**
 * @brief function to download file via HTTP, with type to indicate different handling in callback
 *
 * @param url
 * @param dest_path
 * @param type
 * @return int
 */
int Https_Download(const char *url, const char *dest_path, http_download_type_t type);

/* Same as Https_Download() plus a completion callback; `done_cb` may be NULL,
 * in which case this is exactly Https_Download(). */
int Https_Download_WithResult(const char *url, const char *dest_path, http_download_type_t type,
                              http_download_done_cb_t done_cb, void *user_ctx);

/**
 * @brief function to create API key from uid (device serial number) and secret key
 *
 * @param uid
 * @return uint8_t*
 */
uint8_t* crt_seretkey_from_uid(const char *uid);

/**
 * @brief funtcion to create API key from uid and secret key, return base64 encoded string
 *
 * @param uid
 * @param key
 * @return char*
 */
char* crt_APIKey(const char *uid, const uint8_t *key);

#endif /* __HTTP_DOWNLOAD_H__ */
