#include "transaction_handle.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"

#include "cJSON.h"
#include "audio_PlayMP3.h"
#include "audio_player.h"
#include "soundbox_audio_res.h"
#include "audio_PlayMP3_Transaction.h"
#include "soundbox_function.h"

extern void mqtt_to_queue_raw_menoy(int id, uint64_t money, int len, const char *payload, const char *bank_bin, const char *prefix_sound);
// Các file âm thanh hệ thống (Thay bằng define tương ứng trong soundbox_audio_res.h)
#define SPEAK_FILE_NO_HISTORY     "No12.mp3" // Thay bằng file "Không có giao dịch"
#define SPEAK_FILE_NEWEST         "No11.mp3" // Thay bằng file "Giao dịch mới nhất"
#define SPEAK_FILE_OLDEST         "No10.mp3" // Thay bằng file "Giao dịch cũ nhất"


// #define SPEAK_FILE_NO_HISTORY     "/spiffs/resource/No12.mp3" 
// #define SPEAK_FILE_NEWEST         "/spiffs/resource/No11.mp3" 
// #define SPEAK_FILE_OLDEST         "/spiffs/resource/No10.mp3" 
// #define SPEAK_FILE_ERROR          "/spiffs/resource/error.mp3"

static const char *TAG = "TRANS_HIS";
#define TIME_OUT_PLAY_TRANSACTION_HISTORY 1000 // timeout (ms) để skip xem lịch sử

bool flagCheckConnectedToBE = true;

// Buffer & State
static Transaction transactions_buf[MAX_NUM_OF_TRANSACTION]; 
static volatile int transaction_Count = 0; 
static bool is_speaking_transaction = false; 

static uint64_t get_tick_ms(void) {
    return (uint64_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

void reset_transaction_buffer(void) {
    memset(transactions_buf, 0, sizeof(Transaction) * MAX_NUM_OF_TRANSACTION);
    transaction_Count = 0;
}

cJSON *read_transactionFromfile(void) {
    ESP_LOGI(TAG, "===START READ HISTORY TRANSACTION FROM FILE TRANSACTION====%s", PATH_TRANSACTION_FILE);
    transaction_Count = 0;
    
    struct stat st;
    int ret = stat(PATH_TRANSACTION_FILE, &st);
    ESP_LOGD(TAG, "check file exist: ret= %d", ret);
    
    if (ret != 0) {
        ESP_LOGI(TAG, " file %s not exist", PATH_TRANSACTION_FILE);
        FILE *h = fopen(PATH_TRANSACTION_FILE, "w");
        if (h == NULL) {
            ESP_LOGE(TAG, "log create file failed");
            return NULL;
        } else {
            ESP_LOGI(TAG, "Log create transaction file %s successfully", PATH_TRANSACTION_FILE);
            fclose(h);
            return NULL;
        }
    }

    FILE *handle = fopen(PATH_TRANSACTION_FILE, "r");
    if(handle == NULL) {
        ESP_LOGE(TAG, "log open file fail");
        return NULL;
    }
    ESP_LOGI(TAG, "log open file successfully");

    size_t file_size = st.st_size;
    if (file_size == 0) {
        fclose(handle);
        return NULL;
    }

    char *buffer = (char *)malloc(file_size + 1);
    if (buffer == NULL) {
        ESP_LOGI(TAG, "log malloc heap fail");
        fclose(handle);
        return NULL;
    }

    size_t read_bytes = fread(buffer, 1, file_size, handle);
    ESP_LOGD(TAG, "===============READ_BYTE============%d", (int)read_bytes);
    
    if (read_bytes == 0 && ferror(handle)) {
        ESP_LOGE(TAG, "log read file fail");
        read_bytes = 0;
    }
    ESP_LOGI(TAG, "log read file success");
    fclose(handle);
    
    buffer[read_bytes] = '\0'; 
    cJSON *json = cJSON_Parse((const char *)buffer);

    if (json == NULL) {
        ESP_LOGE(TAG, "log parse json transaction file failed");
        free(buffer);
        return NULL;
    }

    char *json_str = cJSON_PrintUnformatted(json);
    if (json_str) {
        ESP_LOGD(TAG, "file: %s", json_str);
        free(json_str);
    }

    free(buffer);
    return json;
}

int get_transactionFromfile(void) {
    cJSON* transactions_his = read_transactionFromfile();
    if (transactions_his == NULL) {
        ESP_LOGE(TAG, "log transactions_his is NULL");
        return 1;
    }
    
    int number_of_trans = cJSON_GetArraySize(transactions_his);
    if (number_of_trans > MAX_NUM_OF_TRANSACTION) {
       number_of_trans = MAX_NUM_OF_TRANSACTION;
    }
    
    for (int i = 0; i < number_of_trans; i++) {
        cJSON *item = cJSON_GetArrayItem(transactions_his, i);
        if (!item) {
            ESP_LOGI(TAG, "log item is NULL");
            continue;
        }
        cJSON *id = cJSON_GetObjectItem(item, "id");
        cJSON *bankBrandName = cJSON_GetObjectItem(item, "bankBrandName");
        cJSON *accountNumber = cJSON_GetObjectItem(item, "accountNumber");
        cJSON *transactionDate = cJSON_GetObjectItem(item, "transactionDate");
        cJSON *transferType = cJSON_GetObjectItem(item, "transferType");
        cJSON *transferAmount = cJSON_GetObjectItem(item, "transferAmount");
        cJSON *transactionContent = cJSON_GetObjectItem(item, "transactionContent");
        cJSON *referenceCode = cJSON_GetObjectItem(item, "referenceCode");
        
        if (cJSON_IsString(id) && cJSON_IsString(bankBrandName) && cJSON_IsString(accountNumber) && 
            cJSON_IsString(transactionDate) && cJSON_IsString(transferType) && cJSON_IsNumber(transferAmount) && 
            cJSON_IsString(transactionContent) && cJSON_IsString(referenceCode)) {
            
            snprintf(transactions_buf[i].id, sizeof(transactions_buf[i].id), "%s", id->valuestring);
            snprintf(transactions_buf[i].bankBrandName, sizeof(transactions_buf[i].bankBrandName), "%s", bankBrandName->valuestring);
            snprintf(transactions_buf[i].accountNumber, sizeof(transactions_buf[i].accountNumber), "%s", accountNumber->valuestring);
            snprintf(transactions_buf[i].transactionDate, sizeof(transactions_buf[i].transactionDate), "%s", transactionDate->valuestring);
            snprintf(transactions_buf[i].transferType, sizeof(transactions_buf[i].transferType), "%s", transferType->valuestring);
            
            transactions_buf[i].transferAmount = (long long)transferAmount->valuedouble;

            snprintf(transactions_buf[i].transactionContent, sizeof(transactions_buf[i].transactionContent), "%s", transactionContent->valuestring);
            snprintf(transactions_buf[i].referenceCode, sizeof(transactions_buf[i].referenceCode), "%s", referenceCode->valuestring);
        } else {
            ESP_LOGD(TAG, "log error: fields of transactionfromfile are error");
            continue;
        }
        transaction_Count++;
    }
    
    if (number_of_trans < MAX_NUM_OF_TRANSACTION) {
        int num_to_reset = MAX_NUM_OF_TRANSACTION - number_of_trans;
        memset(&transactions_buf[number_of_trans], 0, sizeof(Transaction) * num_to_reset);
    }
    
    cJSON_Delete(transactions_his);
    return 0;
}

Transaction* Create_Transaction_From_Payload(const char *payload) {
    if (payload == NULL) return NULL;

    Transaction *tx = (Transaction *)malloc(sizeof(Transaction));
    if (tx == NULL) {
        return NULL; 
    }

    memset(tx, 0, sizeof(Transaction));

    cJSON *root = cJSON_Parse(payload);
    if (root == NULL) {
        free(tx); 
        return NULL;
    }

    cJSON *item = NULL;

    item = cJSON_GetObjectItemCaseSensitive(root, "id");
    if (cJSON_IsString(item) && item->valuestring) {
        snprintf(tx->id, sizeof(tx->id), "%s", item->valuestring);
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "bankBrandName");
    if (cJSON_IsString(item) && item->valuestring) {
        snprintf(tx->bankBrandName, sizeof(tx->bankBrandName), "%s", item->valuestring);
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "accountNumber");
    if (cJSON_IsString(item) && item->valuestring) {
        snprintf(tx->accountNumber, sizeof(tx->accountNumber), "%s", item->valuestring);
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "transactionDate");
    if (cJSON_IsString(item) && item->valuestring) {
        snprintf(tx->transactionDate, sizeof(tx->transactionDate), "%s", item->valuestring);
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "transferType");
    if (cJSON_IsString(item) && item->valuestring) {
        snprintf(tx->transferType, sizeof(tx->transferType), "%s", item->valuestring);
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "transferAmount");
    if (item != NULL) {
        if (cJSON_IsString(item) && item->valuestring) {
            tx->transferAmount = atoll(item->valuestring);
        } else if (cJSON_IsNumber(item)) {
            tx->transferAmount = (long long)item->valuedouble;
        }
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "transactionContent");
    if (cJSON_IsString(item) && item->valuestring) {
        snprintf(tx->transactionContent, sizeof(tx->transactionContent), "%s", item->valuestring);
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "referenceCode");
    if (cJSON_IsString(item) && item->valuestring) {
        snprintf(tx->referenceCode, sizeof(tx->referenceCode), "%s", item->valuestring);
    }

    cJSON_Delete(root);
    return tx;
}

int push_transactionsTobuffer(cJSON* msg, int sync) {
    ESP_LOGD(TAG, "Nhay vao ham push_transactionsTobuffer\r\r ");
    if (msg == NULL) {
        ESP_LOGD(TAG, "log msg is NULL");
        return 1;
    }
    
    if (transaction_Count > MAX_NUM_OF_TRANSACTION) {
        ESP_LOGD(TAG, "log error: transaction_Count>MAX_NUM_OF_TRANSACTION");
        return 1;
    }
    
    cJSON *id = cJSON_GetObjectItem(msg, "id");
    cJSON *bankBrandName = cJSON_GetObjectItem(msg, "bankBrandName");
    cJSON *accountNumber = cJSON_GetObjectItem(msg, "accountNumber");
    cJSON *transactionDate = cJSON_GetObjectItem(msg, "transactionDate");
    cJSON *transferType = cJSON_GetObjectItem(msg, "transferType");
    cJSON *transferAmount = cJSON_GetObjectItem(msg, "transferAmount");
    cJSON *transactionContent = cJSON_GetObjectItem(msg, "transactionContent");
    cJSON *referenceCode = cJSON_GetObjectItem(msg, "referenceCode");

    /* Kiem tra so tien TRUOC khi cham vao mang.
     *
     * Ban cu dich mang + memset(buf[0]) roi moi tru so tien, nen mot ban tin
     * hong lam hong luon lich su dang co: giao dich cu nhat bi day ra khoi
     * mang va dau mang con lai mot o rong. Ngoai ra khi thieu han truong
     * transferAmount thi ca khoi if bi bo qua ma ham VAN chay tiep - luu mot
     * ban ghi so tien 0 va tang transaction_Count.
     *
     * Khong co so tien hop le thi khong co gi de luu: bo han ban tin, giu
     * nguyen lich su dang co. */
    if (transferAmount == NULL || !cJSON_IsNumber(transferAmount)) {
        ESP_LOGE(TAG, "push: thieu transferAmount hoac sai kieu -> bo ban tin, giu nguyen lich su");
        return 1;
    }
    if (transferAmount->valuedouble <= 0) {
        //audio_player_play_async(SPEAK_FILE_ERROR, true);
        ESP_LOGE(TAG, "transferAmount <= 0 : %lld", (long long)transferAmount->valuedouble);
        return 1;
    }

    for (int i = (MAX_NUM_OF_TRANSACTION - 1); i > 0; i--) {
        transactions_buf[i] = transactions_buf[i-1];
    }
    memset(&transactions_buf[0], 0, sizeof(Transaction));

    transactions_buf[0].transferAmount = (long long)transferAmount->valuedouble;

    if (id != NULL && cJSON_IsString(id)) {
        snprintf(transactions_buf[0].id, sizeof(transactions_buf[0].id), "%s", id->valuestring);
    }
    if (bankBrandName != NULL && cJSON_IsString(bankBrandName)) {
        snprintf(transactions_buf[0].bankBrandName, sizeof(transactions_buf[0].bankBrandName), "%s", bankBrandName->valuestring);
    }
    if (accountNumber != NULL && cJSON_IsString(accountNumber)) {
        snprintf(transactions_buf[0].accountNumber, sizeof(transactions_buf[0].accountNumber), "%s", accountNumber->valuestring);
    }
    if (transactionDate != NULL && cJSON_IsString(transactionDate)) {
        snprintf(transactions_buf[0].transactionDate, sizeof(transactions_buf[0].transactionDate), "%s", transactionDate->valuestring);
    }
    if (transferType != NULL && cJSON_IsString(transferType)) {
        snprintf(transactions_buf[0].transferType, sizeof(transactions_buf[0].transferType), "%s", transferType->valuestring);
    }
    if (transactionContent != NULL && cJSON_IsString(transactionContent)) {
        snprintf(transactions_buf[0].transactionContent, sizeof(transactions_buf[0].transactionContent), "%s", transactionContent->valuestring);
    }
    if (referenceCode != NULL && cJSON_IsString(referenceCode)) {
        snprintf(transactions_buf[0].referenceCode, sizeof(transactions_buf[0].referenceCode), "%s", referenceCode->valuestring);
    }

    if (sync == 0) {
        mqtt_to_queue_raw_menoy(MSG_AUDIO_BAND_MONEY, (uint64_t)transactions_buf[0].transferAmount, 1, transactions_buf[0].id, NULL, NULL);
        ESP_LOGD(TAG, "voice transaction ok");
    }

    ESP_LOGD(TAG, "log push transaction successed");
    if (transaction_Count < MAX_NUM_OF_TRANSACTION) {
        transaction_Count++;
    }
    ESP_LOGD(TAG, "transaction_Count: %d", transaction_Count);
    
    save_transaction_historyTofile();
    return 0;
}

int save_transaction_historyTofile(void) {
    // if (transactions_buf == NULL) {
    //     ESP_LOGD(TAG, "log error para");
    //     return 1;
    // }
    cJSON *rootArray = cJSON_CreateArray();
    for (int i = 0; i < transaction_Count; i++) {
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "id", transactions_buf[i].id);
        cJSON_AddStringToObject(item, "bankBrandName", transactions_buf[i].bankBrandName);
        cJSON_AddStringToObject(item, "accountNumber", transactions_buf[i].accountNumber);
        cJSON_AddStringToObject(item, "transactionDate", transactions_buf[i].transactionDate);
        cJSON_AddStringToObject(item, "transferType", transactions_buf[i].transferType);
        cJSON_AddNumberToObject(item, "transferAmount", (double)transactions_buf[i].transferAmount);
        cJSON_AddStringToObject(item, "transactionContent", transactions_buf[i].transactionContent);
        cJSON_AddStringToObject(item, "referenceCode", transactions_buf[i].referenceCode);
        cJSON_AddItemToArray(rootArray, item);
    }
    
    char *jsonString = cJSON_PrintUnformatted(rootArray); 
    if (jsonString == NULL) {
        ESP_LOGD(TAG, "log unformate failed");
        cJSON_Delete(rootArray);
        return 1;
    }

    FILE *handle = fopen(PATH_TRANSACTION_FILE, "w");
    if (handle != NULL) {
       ESP_LOGD(TAG, "create/ open file success");
       size_t byte_write = fwrite(jsonString, 1, strlen(jsonString), handle);
       ESP_LOGD(TAG, "============byte_write==========:%d", (int)byte_write);
       
       if (byte_write < strlen(jsonString)) {
           ESP_LOGD(TAG, "log save transactiontofile failed");
           free(jsonString);
           cJSON_Delete(rootArray);
           fclose(handle);
           return 1;
       } else {
           ESP_LOGD(TAG, "log write file success");
           free(jsonString);
           cJSON_Delete(rootArray);
           fclose(handle);
       }
    } else {
       ESP_LOGD(TAG, "create/open file failed");
       free(jsonString);
       cJSON_Delete(rootArray);
       return 1;
    }
    
    ESP_LOGD(TAG, "log save transactiontofile successed");
    return 0;
}

int get_numTransactions(void) {
    ESP_LOGD(TAG, "transactionCount: %d", transaction_Count);
    return transaction_Count;
}

int get_Transactions(TransKey_t key, int status) {
    static int index = 0;
    static uint64_t last_tick = 0;
    static uint8_t count_press_key = 0;

    if (status == 0) {//thoát chế độ
        index = 0;
        count_press_key = 0;
        is_speaking_transaction = false;
        return 0;
    }

    if (status == 1) { 
        switch(key) {
            case TRANS_KEY_MODE: { // NÚT FUNC
                ESP_LOGD(TAG, "case MODE: bắt đầu đọc lịch sử giao dịch");
                index = 0; // Bắt đầu luôn từ cái mới nhất (index 0)
                count_press_key = 0;
            
                if (transaction_Count == 0) {
                    Audio_PlayMP3File(SPEAK_FILE_NO_HISTORY); // "Không có lịch sử"
                    is_speaking_transaction = false;
                    return 1;
                } else {
                    // Đọc ngay giao dịch mới nhất
                    Audio_PlayMP3_TransactionHistory((uint64_t)transactions_buf[index].transferAmount);
                    is_speaking_transaction = true;
                }
                break;
            }
            case TRANS_KEY_PLUS: { // giao dịch mới
                if (!is_speaking_transaction) return 0;
                ESP_LOGD(TAG, "case PLUS: chuyển giao dịch mới hơn");
                index = index - 1;
                count_press_key++;
                last_tick = get_tick_ms(); // Bắt đầu đếm ngược 1 giây
                break;
            }
            case TRANS_KEY_LESS: { //giao dịch cũ
                if (!is_speaking_transaction) return 0;
                ESP_LOGD(TAG, "case LESS: Tua ve cai cu hon");
                index = index + 1;
                count_press_key++;
                last_tick = get_tick_ms(); // Bắt đầu đếm ngược 1 giây
                break;
            }
            default:
                break;
        }
    }
    
    // Chờ hết 1 giây để tua nhanh
    if (status == 2 && is_speaking_transaction) {
        // Nếu đã ngưng bấm được 1000ms và trước đó có thao tác tua (count_press_key > 0)
        if ((get_tick_ms() - last_tick > TIME_OUT_PLAY_TRANSACTION_HISTORY) && count_press_key > 0) {
            if (index < 0) {
                ESP_LOGD(TAG, "Đây là giao dịch mới nhất");
                Audio_PlayMP3File(SPEAK_FILE_NEWEST); // "Đây là giao dịch mới nhất"
                index = 0; // Trả lại vị trí giới hạn
            } 
            else if (index >= transaction_Count) {
                ESP_LOGD(TAG, "Đây là giao dịch cuối cùng");
                Audio_PlayMP3File(SPEAK_FILE_OLDEST); // "Đây là giao dịch cuối cùng"
                index = transaction_Count - 1; // Trả lại vị trí giới hạn
            } 
            else {
                ESP_LOGD(TAG, "phát giao dịch ở index: %d=====", index);
                Audio_PlayMP3_TransactionHistory((uint64_t)transactions_buf[index].transferAmount);
            }
            count_press_key = 0; 
        }
    }
    return 1;
}

// ===== Che do nghe lai lich su giao dich bang nut bam (SRS Tingpay_FW05) =====
// index 0 = giao dich moi nhat (push_transactionsTobuffer luon chen dau mang).
static int s_hist_index = 0;

// Ket qua cua lan dich vi tri gan nhat: 0 = binh thuong, +1 = da o giao dich moi
// nhat, -1 = da o giao dich cu nhat. announce() doc co nay de biet phai doc so
// tien hay cau bao bien.
static int s_hist_bound = 0;

/*
 * SRS FW05 tach lam hai nua co chu dich:
 *
 *   _begin()/_move() = DOI VI TRI, chay dong bo trong process_task ngay khi co
 *                      su kien nut.
 *   _announce()      = PHAT, chay o voice_task.
 *
 * Ban cu gop ca hai vao transaction_history_step() chay trong voice_task. Khi
 * nguoi dung bam nhanh lien tiep, lenh moi cat va xa hang doi voice, keo theo
 * mat luon buoc dich cua lenh vua bi bo - bam 4 lan ma chi nhay 3 giao dich.
 * Tach ra thi vi tri luon dung so lan bam ("Moi thao tac tuong ung voi kiem tra
 * mot giao dich"), con phan phat thi lan bam sau duoc quyen cat lan truoc
 * ("uu tien phat voice moi nhat, dung voice dang phat hien tai"), nen bam nhanh
 * N lan chi doc tron giao dich DICH.
 */
int transaction_history_begin(void) {
    s_hist_index = 0;
    s_hist_bound = 0;
    is_speaking_transaction = (transaction_Count > 0);
    ESP_LOGI(TAG, "History: bat dau (count=%d)", transaction_Count);
    return transaction_Count;
}

void transaction_history_move(int dir) {
    s_hist_bound = 0;
    if (transaction_Count == 0) {
        return;
    }
    if (dir > 0) {                              // nut (+): ve giao dich moi hon
        if (s_hist_index - 1 < 0) {
            s_hist_bound = +1;                  // da o moi nhat, giu nguyen vi tri
        } else {
            s_hist_index--;
        }
    } else {                                    // nut (-): ve giao dich cu hon
        if (s_hist_index + 1 >= transaction_Count) {
            s_hist_bound = -1;                  // da o cu nhat, giu nguyen vi tri
        } else {
            s_hist_index++;
        }
    }
    ESP_LOGI(TAG, "History: move dir=%d -> index=%d bound=%d",
             dir, s_hist_index, s_hist_bound);
}

void transaction_history_announce(void) {
    if (transaction_Count == 0) {
        ESP_LOGI(TAG, "History: khong co giao dich");
        Audio_PlayMP3File(SPEAK_FILE_NO_HISTORY); // "Khong co ghi nhan giao dich nao"
        return;
    }
    if (s_hist_bound > 0) {
        ESP_LOGI(TAG, "History: da o giao dich moi nhat");
        Audio_PlayMP3File(SPEAK_FILE_NEWEST);     // "Day la giao dich moi nhat"
    } else if (s_hist_bound < 0) {
        ESP_LOGI(TAG, "History: da o giao dich cuoi cung");
        Audio_PlayMP3File(SPEAK_FILE_OLDEST);     // "Day la giao dich cuoi cung"
    } else {
        ESP_LOGI(TAG, "History: phat giao dich index=%d", s_hist_index);
        Audio_PlayMP3_TransactionHistory((uint64_t)transactions_buf[s_hist_index].transferAmount);
    }
}

void transaction_history_stop(void) {
    s_hist_index = 0;
    is_speaking_transaction = false;
}

long long gen_super_unique(void) {
    static int seeded = 0;

    if (!seeded) {
        srand(time(NULL)); 
        seeded = 1;
    }

    unsigned long long r =
        ((unsigned long long)rand() << 45) ^
        ((unsigned long long)rand() << 30) ^
        ((unsigned long long)rand() << 15) ^
        (unsigned long long)rand();

    const unsigned long long MIN = 800000000ULL;        
    const unsigned long long MAX = 500000000000ULL;     

    return (r % (MAX - MIN + 1)) + MIN;
}

cJSON* gen_transaction_cJSON(void) {
    cJSON *item = cJSON_CreateObject();
    if (item == NULL) return NULL;
    
    ESP_LOGD(TAG, "CHECKK");
    cJSON_AddStringToObject(item, "id", "49681");
    cJSON_AddStringToObject(item, "bankBrandName", "Vietcombank");
    cJSON_AddStringToObject(item, "accountNumber", "0071000888888");
    ESP_LOGD(TAG, "CHECKK");
    cJSON_AddStringToObject(item, "transactionDate", "2023-05-05 19:59:40");
    cJSON_AddStringToObject(item, "transferType", "in");
    
    cJSON_AddNumberToObject(item, "transferAmount", (double)gen_super_unique());
    
    cJSON_AddStringToObject(item, "transactionContent", "chuyen tien mua iphone1");
    cJSON_AddStringToObject(item, "referenceCode", "MBVCB.3278907681");
    
    return item;
}

void test_Transaction(void) {
    ESP_LOGD(TAG, "========================TEST========================");
    cJSON *msg = gen_transaction_cJSON();
    if (msg == NULL) {
        ESP_LOGD(TAG, "msg is NULL");
        return;
    }
    ESP_LOGD(TAG, "push");
    push_transactionsTobuffer(msg, 0);
    cJSON_Delete(msg);
    return;
}

int Handle_Transaction_History(cJSON *payload_json) {
    int has_new_transaction = -1;
    if (!payload_json) return -1;

    cJSON *dataMessage = cJSON_GetObjectItem(payload_json, "dataMessage");
    cJSON *properties = dataMessage ? cJSON_GetObjectItem(dataMessage, "properties") : NULL;
    cJSON *dataArray = properties ? cJSON_GetObjectItem(properties, "data") : NULL;

    if (!dataArray || !cJSON_IsArray(dataArray)) {
        return -1;
    }

    int size = cJSON_GetArraySize(dataArray);
    if (size == 0) {
        return 0;
    }

    if (get_numTransactions() == 0) {
        ESP_LOGD(TAG, "RAM rong, luu tat ca.");
        for (int k = size - 1; k >= 0; k--) {
            cJSON *item = cJSON_GetArrayItem(dataArray, k);
            if (flagCheckConnectedToBE) {
                push_transactionsTobuffer(item, 0);
            } else {
                push_transactionsTobuffer(item, 1);
            }
        }
        flagCheckConnectedToBE = false;
        return 0;
    }

    int indexPosition = -1;
    const char *newest_local_id = transactions_buf[0].id;

    for (int i = 0; i < size; i++) {
        cJSON *item = cJSON_GetArrayItem(dataArray, i);
        cJSON *reqId = cJSON_GetObjectItem(item, "id");
        if (reqId && cJSON_IsString(reqId) && strcmp(reqId->valuestring, newest_local_id) == 0) {
            indexPosition = i;
            break;
        }
    }
    
    if (indexPosition == 0) {
        has_new_transaction = 0;
    } else {
        has_new_transaction = 1;
    }

    ESP_LOGD(TAG, ">>>>> indexPosition = %d", indexPosition);

    if (has_new_transaction == 1) {
        for (int k = indexPosition - 1; k >= 0; k--) {
            cJSON *item = cJSON_GetArrayItem(dataArray, k);
            if (flagCheckConnectedToBE) {
                push_transactionsTobuffer(item, 0);
            } else {
                push_transactionsTobuffer(item, 1);
            }
        }
        flagCheckConnectedToBE = false;
    } 
    else if (has_new_transaction == 0) {
        ESP_LOGD(TAG, ">>>>> KHONG CO GIAO DICH NAO MOI ===== >>>>>");
    } 
    else if (indexPosition == -1) {
        ESP_LOGD(TAG, ">>>>> TAT CA CAC GIAO DICH DEU MOI, LUU TAT CA ===== >>>>>");
        for (int k = size - 1; k >= 0; k--) {
            cJSON *item = cJSON_GetArrayItem(dataArray, k);
            if (flagCheckConnectedToBE) {
                push_transactionsTobuffer(item, 0);
            } else {
                push_transactionsTobuffer(item, 1);
            }
        }
        flagCheckConnectedToBE = false;
    }
    return 0;
}