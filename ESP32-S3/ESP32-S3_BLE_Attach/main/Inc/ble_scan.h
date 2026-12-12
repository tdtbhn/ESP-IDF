/**
 * @file    ble_scan.h
 * @brief   Quét các thiết bị BLE xung quanh và kết nối tới 1 thiết bị (vai trò Central).
 *
 * Module này chạy SONG SONG với ble_conn (vai trò Peripheral): ESP32-S3 vẫn
 * quảng bá cho laptop kết nối, đồng thời có thể quét và chủ động kết nối tới
 * một thiết bị khác.
 *
 * Yêu cầu: gọi ble_conn_init() trước (để khởi tạo NimBLE host).
 * Các hàm trong file này là BLOCKING -> gọi từ task của ứng dụng,
 * KHÔNG gọi từ callback của NimBLE.
 */
#ifndef BLE_SCAN_H
#define BLE_SCAN_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BLE_SCAN_MAX_DEVICES 30 /*!< Số thiết bị tối đa lưu trong danh sách */
#define BLE_SCAN_NAME_MAX    32 /*!< Độ dài tên tối đa (kể cả '\0') */

/** Thông tin 1 thiết bị tìm thấy khi quét. */
typedef struct {
    uint8_t  addr[6];                 /*!< Địa chỉ MAC (little-endian, addr[5] là byte đầu khi in) */
    uint8_t  addr_type;               /*!< BLE_ADDR_PUBLIC / BLE_ADDR_RANDOM ... */
    int8_t   rssi;                    /*!< Cường độ tín hiệu (dBm), càng gần 0 càng mạnh */
    bool     connectable;             /*!< Thiết bị có cho phép kết nối không */
    char     name[BLE_SCAN_NAME_MAX]; /*!< Tên thiết bị, "" nếu không quảng bá tên */
    uint16_t mfg_company;             /*!< Manufacturer Company ID (0xFFFF = không có) */
    uint16_t svc_uuid16;              /*!< Service UUID 16-bit đầu tiên (0 = không có) */
} ble_scan_device_t;

/** Trả về tên hãng từ Company ID (NULL nếu không biết). */
const char *ble_scan_mfg_name(uint16_t company_id);

/**
 * @brief Thêm thiết bị thủ công vào danh sách quét (dùng khi biết MAC nhưng thiết bị không quảng bá).
 * @param addr      Địa chỉ MAC 6 byte (little-endian).
 * @param addr_type Loại địa chỉ (0 = public, 1 = random).
 * @param name      Tên hiển thị (có thể NULL).
 * @return Chỉ số trong danh sách (0-based), hoặc -1 nếu danh sách đầy.
 */
int ble_scan_add_manual(const uint8_t addr[6], uint8_t addr_type, const char *name);

/**
 * @brief Quét thiết bị BLE trong khoảng thời gian cho trước (blocking).
 *        Danh sách cũ bị xoá, kết quả mới được sắp xếp theo RSSI giảm dần.
 * @param duration_ms Thời gian quét (ms), ví dụ 5000.
 * @return ESP_OK; ESP_ERR_INVALID_STATE nếu BLE chưa sẵn sàng; ESP_FAIL nếu lỗi.
 */
esp_err_t ble_scan_start(uint32_t duration_ms);

/** @brief Số thiết bị trong danh sách của lần quét gần nhất. */
int ble_scan_get_count(void);

/**
 * @brief Lấy thông tin thiết bị thứ @p index (0 .. count-1).
 * @return true nếu hợp lệ.
 */
bool ble_scan_get_device(int index, ble_scan_device_t *out);

/**
 * @brief Kết nối tới thiết bị thứ @p index trong danh sách (blocking).
 *        Sau khi kết nối sẽ tự khám phá và in ra các GATT service của thiết bị.
 * @param timeout_ms Thời gian chờ kết nối tối đa (ms).
 * @return ESP_OK nếu kết nối thành công;
 *         ESP_ERR_INVALID_ARG nếu index sai;
 *         ESP_ERR_INVALID_STATE nếu đang kết nối tới thiết bị khác;
 *         ESP_ERR_TIMEOUT / ESP_FAIL nếu kết nối thất bại.
 */
esp_err_t ble_scan_connect(int index, uint32_t timeout_ms);

/** @brief Ngắt kết nối với thiết bị đã chọn (nếu có). */
esp_err_t ble_scan_disconnect(void);

/** @brief Đang kết nối (vai trò Central) tới thiết bị nào đó hay không. */
bool ble_scan_is_connected(void);

/** @brief Lấy thông tin thiết bị đang kết nối. @return false nếu chưa kết nối. */
bool ble_scan_get_connected_device(ble_scan_device_t *out);

/**
 * @brief Gửi yêu cầu kết nối liên tục tới thiết bị thứ @p index.
 *        Vòng lặp: kết nối -> ngắt ngay -> lặp lại.
 *        Chạy cho tới khi gọi ble_scan_flood_stop() hoặc đạt @p max_attempts.
 *
 * Hàm này BLOCKING — gọi từ task ứng dụng, dừng bằng ble_scan_flood_stop()
 * từ task khác (hoặc callback).
 *
 * @param index        Chỉ số thiết bị trong danh sách quét (0-based).
 * @param max_attempts Số lần tối đa (0 = vô hạn cho đến khi stop).
 * @param delay_ms     Thời gian nghỉ giữa mỗi lần thử (ms), 0 = nhanh nhất.
 * @param[out] stats_ok      Nếu != NULL: ghi tổng số lần kết nối thành công.
 * @param[out] stats_fail    Nếu != NULL: ghi tổng số lần kết nối thất bại.
 */
void ble_scan_flood_connect(int index, uint32_t max_attempts, uint32_t delay_ms,
                            uint32_t *stats_ok, uint32_t *stats_fail);

/** @brief Yêu cầu dừng vòng lặp flood (an toàn để gọi từ bất kỳ task/ISR). */
void ble_scan_flood_stop(void);

/** @brief Vòng lặp flood có đang chạy không. */
bool ble_scan_flood_is_running(void);

#ifdef __cplusplus
}
#endif

#endif /* BLE_SCAN_H */
