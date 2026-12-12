/* transaction_log.h - persist the most recent transfer transactions to
 * SPIFFS so they can be replayed (re-announced) later without a network
 * round-trip. */
#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TRANSACTION_LOG_PATH "/spiffs/config/transactions.json"
#define TRANSACTION_LOG_MAX_RECORDS 5

typedef struct {
    char requestId[64];
    int64_t transferAmount;
} transaction_record_t;

/* Persist a new transaction record (newest first). Only the
 * TRANSACTION_LOG_MAX_RECORDS most recent records are kept; older ones are
 * dropped automatically. */
esp_err_t Transaction_Log_Save(const transaction_record_t *record);

/* Load up to max_count most-recent transaction records (newest first) into
 * out[]. Returns the number of records loaded (0..max_count), or -1 on
 * invalid arguments. */
int Transaction_Log_Load(transaction_record_t *out, int max_count);

#ifdef __cplusplus
}
#endif
