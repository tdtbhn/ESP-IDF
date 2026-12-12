/**
 * @file    ble_attack.h
 * @brief   Các phương pháp tấn công BLE (dùng cho kiểm thử bảo mật).
 *
 * Tất cả hàm ble_attack_xxx() đều BLOCKING — gọi từ task ứng dụng.
 * Dừng bằng ble_attack_stop() từ task khác.
 * Yêu cầu: gọi ble_conn_init() trước (NimBLE host đã chạy).
 */
#ifndef BLE_ATTACK_H
#define BLE_ATTACK_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Thống kê kết quả tấn công. */
typedef struct {
    uint32_t attempts;  /*!< Tổng số lần thử */
    uint32_t success;   /*!< Thành công */
    uint32_t fail;      /*!< Thất bại */
} ble_attack_stats_t;

/* ================================================================== */
/* 1. Connection Flood — kết nối/ngắt liên tục                        */
/* ================================================================== */
/**
 * @param dev_index Chỉ số thiết bị trong danh sách ble_scan (0-based).
 * @param stats     Kết quả (có thể NULL).
 */
esp_err_t ble_attack_conn_flood(int dev_index, ble_attack_stats_t *stats);

/* ================================================================== */
/* 2. GATT Flood — spam yêu cầu đọc/ghi GATT liên tục                */
/* ================================================================== */
/**
 * Kết nối -> spam Write Command (no-response) + Read Request lên mọi
 * handle -> nếu bị ngắt thì kết nối lại -> lặp.
 */
esp_err_t ble_attack_gatt_flood(int dev_index, ble_attack_stats_t *stats);

/* ================================================================== */
/* 3. Pair Spam — ghép đôi liên tục                                    */
/* ================================================================== */
/**
 * Kết nối -> gửi Pairing Request -> chờ kết quả -> ngắt -> lặp lại.
 * Gây quá tải flow mã hoá và làm đầy bond storage của target.
 */
esp_err_t ble_attack_pair_spam(int dev_index, ble_attack_stats_t *stats);

/* ================================================================== */
/* 4. Advertisement Clone — giả mạo quảng bá của target                */
/* ================================================================== */
/**
 * Sao chép tên thiết bị target rồi quảng bá y hệt.
 * Các thiết bị Central xung quanh sẽ nhầm và kết nối tới ESP32 thay vì
 * target thật -> kết nối thật bị gián đoạn.
 * Khi dừng sẽ khôi phục tên gốc.
 */
esp_err_t ble_attack_adv_clone(int dev_index);

/* ================================================================== */
/* 5. Scan Request Flood — spam SCAN_REQ                               */
/* ================================================================== */
/**
 * Active scan liên tục với duty-cycle tối đa.
 * Controller sẽ gửi SCAN_REQ cho MỌI gói ADV_IND / ADV_SCAN_IND,
 * target phải trả lời SCAN_RSP -> hao pin + chiếm bandwidth.
 * Lưu ý: ảnh hưởng tất cả thiết bị BLE xung quanh, không chỉ target.
 */
esp_err_t ble_attack_scan_flood(ble_attack_stats_t *stats);

/* ================================================================== */
/* 6. BLE Jam — bão hoà kênh quảng bá (ADV flood + Scan flood)         */
/* ================================================================== */
/**
 * Phát quảng bá non-connectable ở interval tối thiểu + active scan 100%
 * đồng thời trên cả 3 kênh ADV (37, 38, 39).
 * Kết quả: thiết bị xung quanh rất khó phát hiện nhau hoặc thiết lập
 * kết nối mới. Kết nối hiện tại (đã dùng data channel) ít bị ảnh hưởng.
 */
esp_err_t ble_attack_ble_jam(ble_attack_stats_t *stats);

/* ================================================================== */
/* Điều khiển chung                                                    */
/* ================================================================== */

/** Dừng cuộc tấn công đang chạy (gọi từ task/ISR bất kỳ). */
void ble_attack_stop(void);

/** Tấn công có đang chạy không. */
bool ble_attack_is_running(void);

#ifdef __cplusplus
}
#endif

#endif /* BLE_ATTACK_H */
