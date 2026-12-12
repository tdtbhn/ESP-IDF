#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include "cJSON.h"

#include "esp_err.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "mbedtls/aes.h"
#include "mbedtls/base64.h"
#include "mbedtls/md5.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_device.h"
#include "fs_guard.h"

#include "http_download.h"

extern esp_err_t esp_crt_bundle_attach(void *conf);

#define TAG_HTTP "HTTP"

char app_name[64]= {0};

const char BASE_SECRET_KEY[] = "!@#$%^onerehome-o6o12o^689";

int template_calc_file_md5(const char *path, char *md5_out33)
{
    if (!path || !md5_out33) {
        return -1;
    }

    fs_guard_take();
    FILE *f = fopen(path, "rb");
    fs_guard_give();
    if (!f) {
        return -2;
    }

    mbedtls_md5_context ctx;
    mbedtls_md5_init(&ctx);
    mbedtls_md5_starts(&ctx);

    uint8_t buf[4096];
    size_t read_len = 0;
    while ((read_len = fread(buf, 1, sizeof(buf), f)) > 0) {
        mbedtls_md5_update(&ctx, buf, read_len);
    }

    fs_guard_take();
    fclose(f);
    fs_guard_give();

    uint8_t md5_raw[16];
    mbedtls_md5_finish(&ctx, md5_raw);
    mbedtls_md5_free(&ctx);

    for (int i = 0; i < 16; ++i) {
        sprintf(md5_out33 + (i * 2), "%02x", md5_raw[i]);
    }
    md5_out33[32] = '\0';
    return 0;
}

bool Https_Get_DeviceRequest(const char *sn_device, connected_inf *out)
{
    if (!out) {
        ESP_LOGE(TAG_HTTP, "[HTTPS-DEVICE] out is NULL");
        return false;
    }
    memset(out, 0, sizeof(*out));

    if (!sn_device || sn_device[0] == '\0') {
        ESP_LOGE(TAG_HTTP, "[HTTPS-DEVICE] invalid SN");
        return false;
    }

    char url[256] = {0};
    int url_len = snprintf(url, sizeof(url), "%s%s", DEVICE_REQUEST_BASE_URL, sn_device);
    if (url_len <= 0 || url_len >= (int)sizeof(url)) {
        ESP_LOGE(TAG_HTTP, "[HTTPS-DEVICE] URL too long for SN=%s", sn_device);
        return false;
    }

    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = DEVICE_REQUEST_TIMEOUT_MS,
        .skip_cert_common_name_check = true,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        ESP_LOGE(TAG_HTTP, "[HTTPS-DEVICE] esp_http_client_init failed");
        return false;
    }

    esp_http_client_set_header(client, "apikey", DEVICE_REQUEST_APIKEY);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "Accept", "application/json");
    esp_http_client_set_header(client, "User-Agent", "PaymentSpeaker/1.0");

    ESP_LOGI(TAG_HTTP, "[HTTPS-DEVICE] GET %s", url);

    esp_err_t open_ret = esp_http_client_open(client, 0);
    if (open_ret != ESP_OK) {
        ESP_LOGE(TAG_HTTP, "[HTTPS-DEVICE] open failed: %s", esp_err_to_name(open_ret));
        esp_http_client_cleanup(client);
        return false;
    }

    esp_http_client_fetch_headers(client);
    int http_status = esp_http_client_get_status_code(client);

    size_t cap = 2048;
    size_t len = 0;
    char *body = (char *)malloc(cap);
    if (!body) {
        ESP_LOGE(TAG_HTTP, "[HTTPS-DEVICE] OOM allocating response buffer");
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return false;
    }

    char chunk[512];
    int r;
    while ((r = esp_http_client_read(client, chunk, sizeof(chunk))) > 0) {
        if (len + (size_t)r + 1 > cap) {
            size_t new_cap = cap * 2;
            while (len + (size_t)r + 1 > new_cap) {
                new_cap *= 2;
            }
            char *grown = (char *)realloc(body, new_cap);
            if (!grown) {
                ESP_LOGE(TAG_HTTP, "[HTTPS-DEVICE] OOM growing response buffer");
                free(body);
                esp_http_client_close(client);
                esp_http_client_cleanup(client);
                return false;
            }
            body = grown;
            cap = new_cap;
        }
        memcpy(body + len, chunk, (size_t)r);
        len += (size_t)r;
    }
    body[len] = '\0';

    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (http_status < 200 || http_status >= 300) {
        ESP_LOGE(TAG_HTTP, "[HTTPS-DEVICE] HTTP failed: status=%d", http_status);
        free(body);
        return false;
    }

    if (len == 0) {
        ESP_LOGE(TAG_HTTP, "[HTTPS-DEVICE] empty response body");
        free(body);
        return false;
    }

    cJSON *root = cJSON_Parse(body);
    free(body);
    if (!root) {
        ESP_LOGE(TAG_HTTP, "[HTTPS-DEVICE] JSON parse failed");
        return false;
    }

    int api_status = -1;
    char message[96] = {0};
    char description[192] = {0};

    const cJSON *j_status = cJSON_GetObjectItemCaseSensitive(root, "status");
    if (j_status && cJSON_IsNumber(j_status)) {
        api_status = (int)j_status->valuedouble;
    }

    /* message */
    const cJSON *j_message = cJSON_GetObjectItemCaseSensitive(root, "message");
    if (j_message && cJSON_IsString(j_message) && j_message->valuestring) {
        strncpy(message, j_message->valuestring, sizeof(message) - 1);
        message[sizeof(message) - 1] = '\0';
    }

    /* description */
    const cJSON *j_description = cJSON_GetObjectItemCaseSensitive(root, "description");
    if (j_description && cJSON_IsString(j_description) && j_description->valuestring) {
        strncpy(description, j_description->valuestring, sizeof(description) - 1);
        description[sizeof(description) - 1] = '\0';
    }

    const cJSON *j_data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (j_data && cJSON_IsObject(j_data)) {
        const cJSON *item = NULL;

        item = cJSON_GetObjectItemCaseSensitive(j_data, "description");
        if (description[0] == '\0' && item && cJSON_IsString(item) && item->valuestring) {
            strncpy(description, item->valuestring, sizeof(description) - 1);
            description[sizeof(description) - 1] = '\0';
        }

        item = cJSON_GetObjectItemCaseSensitive(j_data, "iotDeviceId");
        if (item && cJSON_IsString(item) && item->valuestring) {
            strncpy(out->device_id, item->valuestring, sizeof(out->device_id) - 1);
            out->device_id[sizeof(out->device_id) - 1] = '\0';
        }
        if (out->device_id[0] == '\0') {
            item = cJSON_GetObjectItemCaseSensitive(j_data, "deviceId");
            if (item && cJSON_IsString(item) && item->valuestring) {
                strncpy(out->device_id, item->valuestring, sizeof(out->device_id) - 1);
                out->device_id[sizeof(out->device_id) - 1] = '\0';
            }
        }

        item = cJSON_GetObjectItemCaseSensitive(j_data, "iotDeviceName");
        if (item && cJSON_IsString(item) && item->valuestring) {
            strncpy(out->device_name, item->valuestring, sizeof(out->device_name) - 1);
            out->device_name[sizeof(out->device_name) - 1] = '\0';
        }
        if (out->device_name[0] == '\0') {
            item = cJSON_GetObjectItemCaseSensitive(j_data, "deviceName");
            if (item && cJSON_IsString(item) && item->valuestring) {
                strncpy(out->device_name, item->valuestring, sizeof(out->device_name) - 1);
                out->device_name[sizeof(out->device_name) - 1] = '\0';
            }
        }

        item = cJSON_GetObjectItemCaseSensitive(j_data, "iotToken");
        if (item && cJSON_IsString(item) && item->valuestring) {
            strncpy(out->accessToken, item->valuestring, sizeof(out->accessToken) - 1);
            out->accessToken[sizeof(out->accessToken) - 1] = '\0';
        }

        item = cJSON_GetObjectItemCaseSensitive(j_data, "appName");
        if (item && cJSON_IsString(item) && item->valuestring) {
            ESP_LOGI(TAG_HTTP, "[HTTPS-DEVICE] appName=%s", item->valuestring);
            strncpy(app_name, item->valuestring, sizeof(app_name) - 1);
            app_name[sizeof(app_name) - 1] = '\0';
            ESP_LOGI(TAG_HTTP, "[HTTPS-DEVICE] app_name=%s", app_name);
        }
        if (out->accessToken[0] == '\0') {
            item = cJSON_GetObjectItemCaseSensitive(j_data, "accessToken");
            if (item && cJSON_IsString(item) && item->valuestring) {
                strncpy(out->accessToken, item->valuestring, sizeof(out->accessToken) - 1);
                out->accessToken[sizeof(out->accessToken) - 1] = '\0';
            }
        }
    }

    cJSON_Delete(root);

    if (api_status == 1) {
        ESP_LOGW(TAG_HTTP, "[HTTPS-DEVICE] uid not provisioned: message=%s description=%s",
                 message, description);
        memset(out, 0, sizeof(*out));
        return false;
    }

    if (api_status != 0) {
        ESP_LOGE(TAG_HTTP, "[HTTPS-DEVICE] API status=%d message=%s description=%s",
                 api_status, message, description);
        memset(out, 0, sizeof(*out));
        return false;
    }

    if (out->device_id[0] == '\0' || out->accessToken[0] == '\0') {
        ESP_LOGE(TAG_HTTP, "[HTTPS-DEVICE] missing iot device fields in success response");
        memset(out, 0, sizeof(*out));
        return false;
    }

    ESP_LOGI(TAG_HTTP, "[HTTPS-DEVICE] success device_id=%s device_name=%s token_len=%u",
             out->device_id, out->device_name, (unsigned)strlen(out->accessToken));
    return true;
}

/* Context handed to the background download task; owns its own copies of
 * every string it needs so Https_Download() can return immediately while
 * the task keeps running. */
typedef struct {
    char url[512];
    char save_path[256];
    char header_apikey[256];
    char header_uid[64];
    http_download_type_t type;
    http_download_done_cb_t done_cb;
    void *done_ctx;
} http_download_task_ctx_t;

/* Outcome of one download attempt: RETRY marks a transient failure worth
 * another pass, FATAL a permanent one (bad URL/credentials). */
typedef enum {
    DL_RESULT_OK = 0,
    DL_RESULT_RETRY,
    DL_RESULT_FATAL,
} http_download_result_t;

/* Largest contiguous internal block - the quantity that actually decides
 * whether mbedTLS can allocate its TLS record buffer. Free heap alone can look
 * healthy while fragmentation still makes a 14 KB allocation impossible. */
static size_t prv_largest_internal_block(void)
{
    return heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

static void prv_log_heap(const char *stage)
{
    ESP_LOGI(TAG_HTTP, "[HTTP-DL] heap %s: free=%u largest=%u",
             stage,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)prv_largest_internal_block());
}

/* Give the heap a bounded chance to recover before spending an attempt on it:
 * the usual cause of fragmentation here is an audio pipeline that frees its
 * ringbuffers and decoder as soon as playback ends. Never aborts - a low heap
 * only warns, the attempt still runs. */
static void prv_wait_for_heap(void)
{
    size_t largest = prv_largest_internal_block();
    uint32_t waited_ms = 0;

    while (largest < HTTP_DOWNLOAD_MIN_FREE_BLOCK && waited_ms < HTTP_DOWNLOAD_HEAP_WAIT_MS) {
        vTaskDelay(pdMS_TO_TICKS(HTTP_DOWNLOAD_HEAP_POLL_MS));
        waited_ms += HTTP_DOWNLOAD_HEAP_POLL_MS;
        largest = prv_largest_internal_block();
    }

    if (largest < HTTP_DOWNLOAD_MIN_FREE_BLOCK) {
        ESP_LOGW(TAG_HTTP, "[HTTP-DL] still low on heap after %u ms: largest=%u (need >= %u), trying anyway",
                 (unsigned)waited_ms, (unsigned)largest, (unsigned)HTTP_DOWNLOAD_MIN_FREE_BLOCK);
    } else if (waited_ms > 0) {
        ESP_LOGI(TAG_HTTP, "[HTTP-DL] heap recovered after %u ms: largest=%u",
                 (unsigned)waited_ms, (unsigned)largest);
    }
}

static http_download_result_t prv_download_attempt(const http_download_task_ctx_t *ctx, int timeout_ms)
{
    esp_http_client_config_t cfg = {
        .url = ctx->url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = timeout_ms,
        .skip_cert_common_name_check = true,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };

    prv_log_heap("before open");

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        ESP_LOGE(TAG_HTTP, "[HTTP-DL] esp_http_client_init failed for %s", ctx->url);
        return DL_RESULT_RETRY;
    }

    esp_http_client_set_header(client, "apikey", ctx->header_apikey);
    esp_http_client_set_header(client, "uid", ctx->header_uid);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "Connection", HTTP_CONNECTION_KEEP_ALIVE ? "keep-alive" : "close");
    esp_http_client_set_header(client, "User-Agent", HTTP_USER_AGENT);

    esp_err_t open_ret = esp_http_client_open(client, 0);
    if (open_ret != ESP_OK) {
        ESP_LOGE(TAG_HTTP, "[HTTP-DL] open failed (%s) for %s", esp_err_to_name(open_ret), ctx->url);
        prv_log_heap("at open failure");
        esp_http_client_cleanup(client);
        return DL_RESULT_RETRY;
    }

    esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status < 200 || status >= 300) {
        ESP_LOGE(TAG_HTTP, "[HTTP-DL] http status=%d for %s", status, ctx->url);
        /* status < 0 means the headers never arrived (TLS/heap/socket error),
         * which is exactly the case worth retrying. */
        if (status < 0) {
            prv_log_heap("at header failure");
        }
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return (status >= 400 && status < 500) ? DL_RESULT_FATAL : DL_RESULT_RETRY;
    }

    char tmp_path[280];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", ctx->save_path);

    fs_guard_take();
    FILE *f = fopen(tmp_path, "wb");
    fs_guard_give();
    if (!f) {
        ESP_LOGE(TAG_HTTP, "[HTTP-DL] failed to open %s for write", tmp_path);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return DL_RESULT_RETRY;
    }

    int content_length = esp_http_client_get_content_length(client);

    char buf[1024];
    int r;
    int total = 0;
    int last_decile = -1;
    bool write_ok = true;
    while ((r = esp_http_client_read(client, buf, sizeof(buf))) > 0) {
        if (fwrite(buf, 1, r, f) != (size_t)r) {
            ESP_LOGE(TAG_HTTP, "[HTTP-DL] write to temp file failed");
            write_ok = false;
            break;
        }
        total += r;
        if (content_length > 0) {
            int percent = (int)(((int64_t)total * 100) / content_length);
            int decile = percent / 10;
            if (decile != last_decile) {
                last_decile = decile;
                ESP_LOGI(TAG_HTTP, "[HTTP-DL] progress: %d%% (%d/%d bytes)",
                         percent, total, content_length);
            }
        }
    }
    if (r < 0) {
        ESP_LOGE(TAG_HTTP, "[HTTP-DL] http read error: %d", r);
        prv_log_heap("at read failure");
        write_ok = false;
    }

    /* A connection that dies mid-body still leaves a well-formed but truncated
     * file; without this check it would be renamed over save_path and treated
     * as a valid package. */
    if (write_ok && content_length > 0 && total != content_length) {
        ESP_LOGE(TAG_HTTP, "[HTTP-DL] truncated body: got %d of %d bytes", total, content_length);
        write_ok = false;
    }

    fs_guard_take();
    fclose(f);
    fs_guard_give();

    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (!write_ok || total == 0) {
        ESP_LOGE(TAG_HTTP, "[HTTP-DL] download failed (type=%d), removing temp file %s", (int)ctx->type, tmp_path);
        fs_guard_take();
        remove(tmp_path);
        fs_guard_give();
        return DL_RESULT_RETRY;
    }

    fs_guard_take();
    if (access(ctx->save_path, F_OK) == 0) {
        remove(ctx->save_path);
    }
    int rename_ret = rename(tmp_path, ctx->save_path);
    if (rename_ret != 0) {
        ESP_LOGW(TAG_HTTP, "[HTTP-DL] rename failed (errno=%d), falling back to copy", errno);
        FILE *fsrc = fopen(tmp_path, "rb");
        FILE *fdst = fsrc ? fopen(ctx->save_path, "wb") : NULL;
        if (fsrc && fdst) {
            char copy_buf[1024];
            size_t n;
            while ((n = fread(copy_buf, 1, sizeof(copy_buf), fsrc)) > 0) {
                fwrite(copy_buf, 1, n, fdst);
            }
        }
        if (fsrc) fclose(fsrc);
        if (fdst) fclose(fdst);
        remove(tmp_path);
    }
    fs_guard_give();

    ESP_LOGI(TAG_HTTP, "[HTTP-DL] download complete (type=%d) %d bytes -> %s",
             (int)ctx->type, total, ctx->save_path);

    return DL_RESULT_OK;
}

static void http_download_task(void *arg)
{
    http_download_task_ctx_t *ctx = (http_download_task_ctx_t *)arg;

    /* voice.zip (RES_OTA) can be much larger than other resources, so it
     * gets a longer per-read socket timeout than the default. */
    int timeout_ms = (ctx->type == HTTP_DOWNLOAD_TYPE_RES_OTA)
        ? HTTP_DOWNLOAD_RES_OTA_TIMEOUT_MS
        : HTTP_DOWNLOAD_DEFAULT_TIMEOUT_MS;

    http_download_result_t res = DL_RESULT_RETRY;
    int attempt = 1;

    for (; attempt <= HTTP_DOWNLOAD_MAX_ATTEMPTS; ++attempt) {
        if (attempt > 1) {
            /* Linear backoff: heap pressure from a concurrent audio pipeline
             * clears within a couple of seconds, so waiting longer than that
             * only eats into the caller's download timeout. */
            uint32_t delay_ms = (uint32_t)HTTP_DOWNLOAD_RETRY_BASE_DELAY_MS * (uint32_t)(attempt - 1);
            ESP_LOGW(TAG_HTTP, "[HTTP-DL] attempt %d/%d failed, retrying in %u ms",
                     attempt - 1, HTTP_DOWNLOAD_MAX_ATTEMPTS, (unsigned)delay_ms);
            vTaskDelay(pdMS_TO_TICKS(delay_ms));
        }

        prv_wait_for_heap();

        res = prv_download_attempt(ctx, timeout_ms);
        if (res != DL_RESULT_RETRY) {
            break;
        }
    }

    if (res != DL_RESULT_OK) {
        ESP_LOGE(TAG_HTTP, "[HTTP-DL] giving up (type=%d, %s) after %d attempt(s): %s",
                 (int)ctx->type,
                 (res == DL_RESULT_FATAL) ? "permanent error" : "transient errors",
                 (attempt > HTTP_DOWNLOAD_MAX_ATTEMPTS) ? HTTP_DOWNLOAD_MAX_ATTEMPTS : attempt,
                 ctx->url);
    }

    /* Tell the caller how it ended before the context is freed: without this
     * a waiting caller can only poll save_path and has no way to tell "still
     * downloading" from "downloader already gave up". */
    if (ctx->done_cb) {
        ctx->done_cb(ctx->save_path, ctx->type, res == DL_RESULT_OK, ctx->done_ctx);
    }

    free(ctx);
    vTaskDelete(NULL);
}

int Https_Download_WithResult(const char *url, const char *dest_path, http_download_type_t type,
                              http_download_done_cb_t done_cb, void *user_ctx)
{
    const char *dl_url = url;
    const char *save_path = dest_path;
    const char *default_path = CUSTOMER_DEFAULT_PATH;
    uint8_t *api_key = NULL;
    char *api_key_b64 = NULL;
    http_download_task_ctx_t *task_ctx = NULL;
    int ret = -1;

    const char *sn_device = app_device_sn();
    if (!sn_device || sn_device[0] == '\0') {
        ESP_LOGE(TAG_HTTP, "[HTTP-DL] device SN not available");
        goto cleanup;
    }
    ESP_LOGI(TAG_HTTP, "Using SN device: %s", sn_device);

    api_key = crt_seretkey_from_uid(sn_device);
    if (!api_key) {
        ESP_LOGE(TAG_HTTP, "[HTTP-DL] failed to derive secret key from SN");
        goto cleanup;
    }

    api_key_b64 = crt_APIKey(sn_device, api_key);
    if (!api_key_b64) {
        ESP_LOGE(TAG_HTTP, "[HTTP-DL] failed to create API key");
        goto cleanup;
    }

    if (!dl_url || dl_url[0] == '\0') {
        ESP_LOGE(TAG_HTTP, "[HTTP-DL] invalid download URL");
        goto cleanup;
    }

    if (!save_path || save_path[0] == '\0') {
        save_path = default_path;
    }
    if (!save_path || save_path[0] == '\0') {
        ESP_LOGE(TAG_HTTP, "[HTTP-DL] invalid save path");
        goto cleanup;
    }

    task_ctx = (http_download_task_ctx_t *)calloc(1, sizeof(*task_ctx));
    if (!task_ctx) {
        ESP_LOGE(TAG_HTTP, "[HTTP-DL] OOM allocating task context");
        goto cleanup;
    }
    strncpy(task_ctx->url, dl_url, sizeof(task_ctx->url) - 1);
    strncpy(task_ctx->save_path, save_path, sizeof(task_ctx->save_path) - 1);
    strncpy(task_ctx->header_apikey, api_key_b64, sizeof(task_ctx->header_apikey) - 1);
    strncpy(task_ctx->header_uid, sn_device, sizeof(task_ctx->header_uid) - 1);
    task_ctx->type = type;
    task_ctx->done_cb = done_cb;
    task_ctx->done_ctx = user_ctx;

    ESP_LOGI(TAG_HTTP, "API key for download: %s", api_key_b64);
    ESP_LOGI(TAG_HTTP, "[HTTP-DL] queue authenticated download (type=%d): %s -> %s",
             (int)type, dl_url, save_path);

    if (xTaskCreate(http_download_task, "http_dl", 8192, task_ctx, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG_HTTP, "[HTTP-DL] failed to create download task");
        free(task_ctx);
        goto cleanup;
    }

    ret = 0;

cleanup:
    free(api_key);
    free(api_key_b64);
    return ret;
}

/* Backwards-compatible wrappers */
int Https_Download(const char *url, const char *dest_path, http_download_type_t type)
{
    return Https_Download_WithResult(url, dest_path, type, NULL, NULL);
}

int Https_Download_CustomerAppBin(const char *url, const char *dest_path)
{
    return Https_Download(url, dest_path, HTTP_DOWNLOAD_TYPE_FW_OTA);
}

int Https_Download_ZipFile(const char *url, const char *Bank_Name)
{
    return Https_Download_ZipFileWithResult(url, Bank_Name, NULL, NULL);
}

int Https_Download_ZipFileWithResult(const char *url, const char *Bank_Name,
                                     http_download_done_cb_t done_cb, void *user_ctx)
{
    char built_path[160];
    const char *final_path = Bank_Name;

    if (!Bank_Name || Bank_Name[0] == '\0')
    {
        final_path = CUSTOMER_DEFAULT_PATH;
    }
    else
    {
        /* detect if caller passed a bank code (e.g., "MSB", "BIDV") vs a full path
         * treat as bank code when the string contains no path separators, no colon and no dot
         */
        bool looks_like_bank = true;
        for (const char *p = Bank_Name; *p; ++p) {
            if (*p == '/' || *p == '\\' || *p == ':' || *p == '.') {
                looks_like_bank = false;
                break;
            }
        }
        if (looks_like_bank) {
            snprintf(built_path, sizeof(built_path), "%s/voice_%s.zip", CUSTOMER_DEFAULT_PATH, Bank_Name);
            built_path[sizeof(built_path) - 1] = '\0';
            final_path = built_path;
        }
        ESP_LOGI(TAG_HTTP, "Bank_Name '%s' treated as path '%s'", Bank_Name, final_path);
    }

    return Https_Download_WithResult(url, final_path, HTTP_DOWNLOAD_TYPE_RES_OTA,
                                     done_cb, user_ctx);
}

/**
 * @brief function to create secret key from uid (device serial number)
 * @param uid
 * @return uint8_t* secret key in uint8_t[32] format
 * @author ThangDH
 */
uint8_t* crt_seretkey_from_uid(const char *uid){
    if (!uid) return NULL;

    size_t uid_len = strlen(uid);
    char *uid_clean = (char*)malloc(uid_len + 1);
    if (!uid_clean) return NULL;
    int clean_idx = 0;
    for (size_t i = 0; i < uid_len; i++) {
        if (uid[i] != '-') {
            uid_clean[clean_idx++] = uid[i];
        }
    }
    uid_clean[clean_idx] = '\0';

    // 2. L?y 6 k? t? cu?i c?ng
    size_t clean_len = strlen(uid_clean);
    if (clean_len < 6) {
        free(uid_clean);
        return NULL;
    }
    const char *last6 = uid_clean + (clean_len - 6);

    // 3. Gh?p v?i BASE_SECRET_KEY d? t?o string key
    char temp_key[64];
    snprintf(temp_key, sizeof(temp_key), "%s%s", BASE_SECRET_KEY, last6);
    free(uid_clean);

    // 4. Convert sang uint8_t[32] cho AES-256
    uint8_t *secret_key = (uint8_t*)malloc(32);
    if (!secret_key) return NULL;
    memset(secret_key, 0, 32);
    size_t key_len = strlen(temp_key);
    if (key_len < 32) {
        memcpy(secret_key, temp_key, key_len);
    } else {
        memcpy(secret_key, temp_key, 32);
    }

    return secret_key;
}

/**
 * @brief function to create API key from uid and secret key
 * @param uid SN of device (full)
 * @param key (secret key in uint8_t[32] format)
 * @return char* base64 encoded API key
 * @author ThangDH
 */
char* crt_APIKey(const char *uid, const uint8_t *key){
    if (!uid || !key) return NULL;

    // M? h?a to?n b? uid (kh?ng c?t)
    size_t msg_len = strlen(uid);
    size_t padded_len = ((msg_len + BLOCK_SIZE - 1) / BLOCK_SIZE) * BLOCK_SIZE;
    uint8_t *buffer = (uint8_t*)malloc(padded_len);
    if (!buffer) return NULL;
    memset(buffer, 0, padded_len);
    memcpy(buffer, uid, msg_len);

    mbedtls_aes_context aes_ctx;
    mbedtls_aes_init(&aes_ctx);
    if (mbedtls_aes_setkey_enc(&aes_ctx, key, 256) != 0) {
        mbedtls_aes_free(&aes_ctx);
        free(buffer);
        return NULL;
    }
    for (size_t i = 0; i < padded_len; i += BLOCK_SIZE) {
        mbedtls_aes_crypt_ecb(&aes_ctx, MBEDTLS_AES_ENCRYPT, buffer + i, buffer + i);
    }
    mbedtls_aes_free(&aes_ctx);

    // Encode base64 v? tr? v? string
    size_t b64_len = 0;
    mbedtls_base64_encode(NULL, 0, &b64_len, buffer, padded_len);
    char *api_key_b64 = (char*)malloc(b64_len + 1);
    if (!api_key_b64) {
        free(buffer);
        return NULL;
    }
    
    size_t written = 0;
    if (mbedtls_base64_encode((unsigned char*)api_key_b64, b64_len, &written, buffer, padded_len) != 0) {
        free(api_key_b64);
        free(buffer);
        return NULL;
    }
    api_key_b64[written] = '\0';

    free(buffer);
    return api_key_b64;
}
