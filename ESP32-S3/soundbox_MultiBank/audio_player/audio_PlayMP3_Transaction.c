#include "audio_PlayMP3_Transaction.h"

#include <stdbool.h>
#include <stdio.h>

#include "audio_PlayMP3.h"
#include "audio_player.h"
#include "esp_log.h"
#include "esp_heap_caps.h"

#define MAX_AMOUNT_GROUPS 4
#define MAX_AMOUNT_AUDIO_FILES 16
#define AUDIO_FILE_NAME_SIZE 16
#define MAX_TRANSACTION_URI_LIST 1024

static const char *TAG = "AUDIO_TRANSACTION";

typedef struct {
    char names[MAX_AMOUNT_AUDIO_FILES][AUDIO_FILE_NAME_SIZE];
    size_t count;
} amount_audio_sequence_t;

static const char *const s_units[MAX_AMOUNT_GROUPS] = {
    "",
    "t.mp3",
    "m.mp3",
    "b.mp3",
};

static esp_err_t add_audio_name(amount_audio_sequence_t *sequence,
                                const char *name)
{
    if (sequence == NULL || name == NULL ||
        sequence->count >= MAX_AMOUNT_AUDIO_FILES) {
        return ESP_ERR_INVALID_SIZE;
    }

    int length = snprintf(sequence->names[sequence->count],
                          AUDIO_FILE_NAME_SIZE, "%s", name);
    if (length < 0 || length >= AUDIO_FILE_NAME_SIZE) {
        return ESP_ERR_INVALID_SIZE;
    }

    sequence->count++;
    return ESP_OK;
}

static esp_err_t add_number_file(amount_audio_sequence_t *sequence,
                                 unsigned value,
                                 bool pad_two)
{
    char name[AUDIO_FILE_NAME_SIZE];
    int length = snprintf(name, sizeof(name),
                          pad_two ? "%02u.mp3" : "%u.mp3", value);
    if (length < 0 || length >= (int)sizeof(name)) {
        return ESP_ERR_INVALID_SIZE;
    }

    return add_audio_name(sequence, name);
}

static esp_err_t amount_to_sequence(uint64_t amount,
                                    amount_audio_sequence_t *sequence)
{
    int groups[MAX_AMOUNT_GROUPS] = {0};
    int group_count = 0;

    if (sequence == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (amount == 0) {
        return add_audio_name(sequence, "0.mp3");
    }

    while (amount > 0 && group_count < MAX_AMOUNT_GROUPS) {
        groups[group_count++] = (int)(amount % 1000U);
        amount /= 1000U;
    }

    if (amount > 0) {
        ESP_LOGE(TAG, "Amount exceeds supported range");
        return ESP_ERR_NOT_SUPPORTED;
    }

    for (int group = group_count - 1; group >= 0; --group) {
        int current = groups[group];
        int hundred = current / 100;
        int remainder = current % 100;
        esp_err_t ret;

        if (current == 0) {
            continue;
        }

        if (hundred > 0) {
            ret = add_number_file(sequence, (unsigned)(hundred * 100), false);
            if (ret != ESP_OK) {
                return ret;
            }
        } else if (group < group_count - 1) {
            /* Giu hang tram o nhom thap: 15.012.301 -> 15 trieu,
             * khong tram 12 nghin, 3 tram 01. */
            ret = add_audio_name(sequence, "0h.mp3");
            if (ret != ESP_OK) {
                return ret;
            }
        }

        if (remainder > 0) {
            bool pad_two = remainder < 10 &&
                           (hundred > 0 || group < group_count - 1);
            ret = add_number_file(sequence, (unsigned)remainder, pad_two);
            if (ret != ESP_OK) {
                return ret;
            }
        }

        if (group > 0) {
            ret = add_audio_name(sequence, s_units[group]);
            if (ret != ESP_OK) {
                return ret;
            }
        }
    }

    return ESP_OK;
}

static esp_err_t build_transaction_uri_list(uint64_t amount, const char *prefix,
                                            char *uri_list, size_t uri_list_size)
{
    amount_audio_sequence_t sequence = {0};
    esp_err_t ret = add_audio_name(&sequence, prefix);
    if (ret == ESP_OK) {
        ret = amount_to_sequence(amount, &sequence);
    }
    if (ret == ESP_OK) {
        ret = add_audio_name(&sequence, "money.mp3");
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Cannot parse amount %llu: %s",
                 (unsigned long long)amount, esp_err_to_name(ret));
        return ret;
    }

    size_t uri_list_length = 0;
    audio_voice_region_t region = Audio_GetVoiceRegion();

    for (size_t i = 0; i < sequence.count; ++i) {
        char path[128];
        ret = Audio_ParseMP3Path(sequence.names[i], region, path, sizeof(path));
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Cannot resolve transaction file %s",
                     sequence.names[i]);
            return ret;
        }

        int length = snprintf(uri_list + uri_list_length,
                              uri_list_size - uri_list_length,
                              "%s%s", i == 0 ? "" : ",", path);
        if (length < 0 || (size_t)length >= uri_list_size - uri_list_length) {
            ESP_LOGE(TAG, "Transaction URI list is too long");
            return ESP_ERR_INVALID_SIZE;
        }
        uri_list_length += (size_t)length;
    }

    return ESP_OK;
}

static esp_err_t play_transaction(uint64_t amount, const char *prefix,
                                  audio_prio_t prio)
{
    char uri_list[MAX_TRANSACTION_URI_LIST] = {0};
    esp_err_t ret = build_transaction_uri_list(amount, prefix, uri_list, sizeof(uri_list));
    if (ret != ESP_OK) {
        return ret;
    }

    ESP_LOGI(TAG, "Play transaction sequence: %s", uri_list);
    return audio_player_play_path_sequence_sync_prio(uri_list, prio);
}

/* Thong bao bien dong so du: lan uu tien - chen len truoc moi tieng dang cho va
 * khong bao gio bi cat ngang (SRS Tingpay_FW03: cac ban tin giao dich phat lan
 * luot, khong phat de len nhau). */
esp_err_t Audio_PlayMP3_Transaction(uint64_t amount)
{
    return play_transaction(amount, "r.mp3", AUDIO_PRIO_URGENT);
}

/* Nghe lai lich su: lan thuong - nhuong duong khi co giao dich moi ve. */
esp_err_t Audio_PlayMP3_TransactionHistory(uint64_t amount)
{
    return play_transaction(amount, "No9.mp3", AUDIO_PRIO_NORMAL);
}

/*
 * SRS Tingpay_FW03: "Thong bao giao dich moi duoc phat lan luot, khong bi phat
 * de ngay ca trong truong hop trong thoi gian ngan Loa nhan duoc nhieu bien
 * dong so du."
 *
 * Submit THANG vao hang doi URGENT cua audio_player (khong qua hang doi/task
 * trung gian nao): tra ve ngay cho nguoi goi (process_task khong bi block ~6s
 * cho doc xong so tien), va khong con khe ho race giua "giao dich truoc vua
 * phat xong" - "giao dich sau kip xep hang lai" - khe ho do truoc day co the
 * de mot ban tin NORMAL khac (vd trang thai mang/pin) chen vao giua trong luc
 * backlog URGENT van con.
 */
esp_err_t Audio_EnqueueTransaction(uint64_t amount)
{
    char uri_list[MAX_TRANSACTION_URI_LIST] = {0};
    esp_err_t ret = build_transaction_uri_list(amount, "r.mp3", uri_list, sizeof(uri_list));
    if (ret != ESP_OK) {
        return ret;
    }

    ret = audio_player_play_path_sequence_async_prio(uri_list, AUDIO_PRIO_URGENT);
    if (ret != ESP_OK) {
        /* Mat mot thong bao giao dich la loi nghiem trong, phai keu to. */
        ESP_LOGE(TAG, "Transaction queue full, DROPPED amount %llu",
                 (unsigned long long)amount);
        /* DEBUG: heap tai thoi diem drop - de doi chieu voi log heap trong
         * audio_player.c (play_seq:before/after) xem co dang tut dan khong. */
        ESP_LOGW(TAG, "HEAP[txn_drop] free8=%u internal=%u largest_internal=%u",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        return ret;
    }
    ESP_LOGW(TAG, "Announce %llu (urgent pending=%d)",
             (unsigned long long)amount, audio_player_urgent_pending_count());
    return ESP_OK;
}

int Audio_TransactionPendingCount(void)
{
    return audio_player_urgent_pending_count();
}

void PlayMP3_Transaction(uint64_t amount)
{
    (void)Audio_PlayMP3_Transaction(amount);
}

void PlayMP3_TransactionHistory(uint64_t amount)
{
    (void)Audio_PlayMP3_TransactionHistory(amount);
}
