#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include "cJSON.h"
#include <stdint.h>
#include <stdbool.h>

// Đường dẫn lưu file trên phân vùng SPIFFS của project mới
#define PATH_TRANSACTION_FILE "/spiffs/config/transaction_history.json" 
#define MAX_NUM_OF_TRANSACTION 5  // Lưu tối đa 5 giao dịch

// Struct một phần tử trong lịch sử giao dịch
typedef struct {
    char id[16];                     //"id": "49685"
    char bankBrandName[32];          //"bankBrandName": "Vietcombank"
    char accountNumber[24];          //"accountNumber": "0071000888888"
    char transactionDate[24];        //"transactionDate": "2023-05-05 19:59:44"
    char transferType[8];            //"transferType":"in"
    int64_t transferAmount;          //"transferAmount":2277000
    char transactionContent[64];     //"transactionContent": "chuyen tien mua iphone4"
    char referenceCode[32];          //"referenceCode":"MBVCB.3278907684"
} Transaction;

// Enum mô phỏng các phím bấm xem lịch sử
typedef enum {
    TRANS_KEY_MODE = 0,
    TRANS_KEY_PLUS,
    TRANS_KEY_LESS,
    TRANS_KEY_NONE, // Dùng khi muốn xử lí logic kiểm tra timeout không có phím
} TransKey_t;

// APIs
void reset_transaction_buffer(void);
cJSON *read_transactionFromfile(void);
int get_transactionFromfile(void);
int save_transaction_historyTofile(void);
int push_transactionsTobuffer(cJSON* msg, int sync); 
int get_Transactions(TransKey_t key, int status);
int get_numTransactions(void);

// ===== Che do nghe lai lich su giao dich bang nut bam (SRS Tingpay_FW05) =====
//
// Viec DOI VI TRI va viec PHAT duoc tach doi:
//   _begin()/_move() goi tu process_task, chi cham vao vi tri, tra ve ngay;
//   _announce()      goi tu voice_task, chi phat (block den khi xong).
// Nho vay bam nhanh lien tiep van dich dung so buoc (SRS: "Moi thao tac tuong
// ung voi kiem tra mot giao dich") trong khi lan bam sau van duoc quyen cat
// tieng cua lan truoc (SRS: "uu tien phat voice moi nhat, dung voice dang phat
// hien tai"), nen chi giao dich DICH duoc doc tron.

// Vao che do: dua vi tri ve giao dich moi nhat (index 0).
// Tra ve so giao dich hien co (0 = khong co gi de nghe).
int transaction_history_begin(void);
// Duyet 1 buoc: dir > 0 (nut +) ve giao dich moi hon, dir < 0 (nut -) ve giao
// dich cu hon. Cham bien thi giu nguyen vi tri va ghi nho de _announce() doc
// cau bao bien. KHONG phat gi ca.
void transaction_history_move(int dir);
// Phat noi dung tai vi tri hien tai: so tien cua giao dich, hoac No10/No11 khi
// da cham bien, hoac No12 khi khong co giao dich nao.
void transaction_history_announce(void);
// Thoat che do: reset vi tri duyet, khong phat voice.
void transaction_history_stop(void);
Transaction* Create_Transaction_From_Payload(const char *payload);
int Handle_Transaction_History(cJSON *payload_json);

#ifdef __cplusplus
}
#endif