#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "cJSON.h"

#include "fs_guard.h"
#include "transaction_log.h"

static const char *TAG = "TRANSACTION_LOG";

#define TRANSACTION_LOG_READ_BUF_SIZE 4096

/* Read the log file (if any) and return it as a cJSON array; an empty/
 * missing/corrupt file yields a fresh empty array rather than an error, so
 * callers can always append to *out_array. */
static esp_err_t transaction_log_read_all(cJSON **out_array)
{
    *out_array = NULL;

    char *buf = (char *)malloc(TRANSACTION_LOG_READ_BUF_SIZE);
    if (!buf) {
        return ESP_ERR_NO_MEM;
    }

    fs_guard_take();
    FILE *f = fopen(TRANSACTION_LOG_PATH, "r");
    size_t n = 0;
    if (f) {
        n = fread(buf, 1, TRANSACTION_LOG_READ_BUF_SIZE - 1, f);
        fclose(f);
    }
    fs_guard_give();
    buf[n] = '\0';

    cJSON *root = (n > 0) ? cJSON_Parse(buf) : NULL;
    free(buf);

    if (root && cJSON_IsArray(root)) {
        *out_array = root;
        return ESP_OK;
    }
    if (root) {
        cJSON_Delete(root);
    }

    *out_array = cJSON_CreateArray();
    return *out_array ? ESP_OK : ESP_ERR_NO_MEM;
}

static cJSON *transaction_record_to_json(const transaction_record_t *record)
{
    cJSON *item = cJSON_CreateObject();
    if (!item) {
        return NULL;
    }
    cJSON_AddStringToObject(item, "requestId", record->requestId);
    cJSON_AddNumberToObject(item, "transferAmount", (double)record->transferAmount);
    return item;
}

static void json_to_transaction_record(const cJSON *item, transaction_record_t *record)
{
    memset(record, 0, sizeof(*record));
    if (!item) {
        return;
    }

    const cJSON *v;
    v = cJSON_GetObjectItemCaseSensitive(item, "requestId");
    if (cJSON_IsString(v) && v->valuestring) {
        snprintf(record->requestId, sizeof(record->requestId), "%s", v->valuestring);
    }
    v = cJSON_GetObjectItemCaseSensitive(item, "transferAmount");
    if (cJSON_IsNumber(v)) {
        record->transferAmount = (int64_t)v->valuedouble;
    }
}

esp_err_t Transaction_Log_Save(const transaction_record_t *record)
{
    if (!record) {
        return ESP_ERR_INVALID_ARG;
    }

    cJSON *arr = NULL;
    esp_err_t ret = transaction_log_read_all(&arr);
    if (ret != ESP_OK) {
        return ret;
    }

    cJSON *new_item = transaction_record_to_json(record);
    if (!new_item) {
        cJSON_Delete(arr);
        return ESP_ERR_NO_MEM;
    }

    /* Newest-first: insert at head, then drop anything past the cap. */
    cJSON_InsertItemInArray(arr, 0, new_item);
    while (cJSON_GetArraySize(arr) > TRANSACTION_LOG_MAX_RECORDS) {
        cJSON_DeleteItemFromArray(arr, TRANSACTION_LOG_MAX_RECORDS);
    }

    char *json = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    if (!json) {
        return ESP_ERR_NO_MEM;
    }

    ret = ESP_FAIL;
    if (fs_guard_take_timeout(pdMS_TO_TICKS(2000))) {
        mkdir("/spiffs/config", 0775);
        FILE *f = fopen(TRANSACTION_LOG_PATH, "w");
        if (f) {
            fputs(json, f);
            fclose(f);
            ret = ESP_OK;
            ESP_LOGI(TAG, "Saved transaction requestId=%s amount=%lld",
                     record->requestId, (long long)record->transferAmount);
        } else {
            ESP_LOGW(TAG, "Failed to open %s for write", TRANSACTION_LOG_PATH);
        }
        fs_guard_give();
    } else {
        ESP_LOGW(TAG, "fs_guard busy, skip saving transaction log");
    }
    cJSON_free(json);
    return ret;
}

int Transaction_Log_Load(transaction_record_t *out, int max_count)
{
    if (!out || max_count <= 0) {
        return -1;
    }

    cJSON *arr = NULL;
    if (transaction_log_read_all(&arr) != ESP_OK) {
        return -1;
    }

    int total = cJSON_GetArraySize(arr);
    int n = total < max_count ? total : max_count;
    for (int i = 0; i < n; ++i) {
        json_to_transaction_record(cJSON_GetArrayItem(arr, i), &out[i]);
    }
    cJSON_Delete(arr);
    return n;
}
