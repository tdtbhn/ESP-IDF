/**
 * @file    ble_conn.h
 * @brief   Thư viện kết nối BLE (NimBLE) giữa ESP32-S3 và laptop/điện thoại.
 *
 * ESP32-S3 đóng vai trò BLE Peripheral (GATT Server) với 2 nhóm dịch vụ:
 *  - HID (bàn phím) + Battery + Device Info: Windows có driver sẵn nên sau
 *    khi ghép đôi trong Settings sẽ tự kết nối lại và hiển thị "Connected".
 *  - Nordic UART Service (NUS): "cổng serial qua BLE" để trao đổi dữ liệu
 *    tuỳ ý với ứng dụng trên laptop (Python bleak, nRF Connect, Web Bluetooth).
 *
 *   Service : 6E400001-B5A3-F393-E0A9-E50E24DCCA9E
 *   RX char : 6E400002-...  (laptop -> ESP32, Write / Write Without Response)
 *   TX char : 6E400003-...  (ESP32 -> laptop, Notify)
 */
#ifndef BLE_CONN_H
#define BLE_CONN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Callback khi nhận dữ liệu từ laptop (chạy trong task của NimBLE host,
 *  không nên block lâu trong callback). */
typedef void (*ble_conn_rx_cb_t)(const uint8_t *data, size_t len);

/** Callback khi trạng thái kết nối thay đổi. */
typedef void (*ble_conn_state_cb_t)(bool connected);

/** Cấu hình khởi tạo. */
typedef struct {
    const char          *device_name; /*!< Tên hiển thị khi quét (tối đa 29 ký tự) */
    ble_conn_rx_cb_t     on_receive;  /*!< Có thể NULL */
    ble_conn_state_cb_t  on_state;    /*!< Có thể NULL */
} ble_conn_config_t;

/**
 * @brief Khởi tạo NVS, BLE stack, GATT server và bắt đầu quảng bá.
 *        Tự động quảng bá lại sau khi laptop ngắt kết nối.
 */
esp_err_t ble_conn_init(const ble_conn_config_t *cfg);

/**
 * @brief Gửi dữ liệu tới laptop qua Notify (tự động chia gói theo MTU).
 * @return ESP_OK; ESP_ERR_INVALID_STATE nếu chưa kết nối hoặc laptop chưa
 *         bật notify; ESP_ERR_NO_MEM / ESP_FAIL nếu gửi lỗi.
 */
esp_err_t ble_conn_send(const uint8_t *data, size_t len);

/** @brief Gửi chuỗi kết thúc bằng '\0'. */
esp_err_t ble_conn_send_str(const char *str);

/** @brief Đã có thiết bị kết nối hay chưa. */
bool ble_conn_is_connected(void);

/** @brief Laptop đã đăng ký nhận Notify (sẵn sàng nhận dữ liệu) hay chưa. */
bool ble_conn_is_ready(void);

/**
 * @brief Gửi báo cáo bàn phím HID tới laptop.
 * @param modifier Bit Ctrl/Shift/Alt/GUI (0x02 = Left Shift, ...)
 * @param keys     6 mã phím HID (0x04 = 'a' ...), NULL = nhả hết phím.
 * @note  Sau khi nhấn, cần gọi lại với keys = NULL để nhả phím.
 */
esp_err_t ble_conn_hid_send_keys(uint8_t modifier, const uint8_t keys[6]);

/** @brief Cập nhật mức pin (0-100%) hiển thị trong Windows Settings. */
esp_err_t ble_conn_set_battery_level(uint8_t percent);

/** @brief Chủ động ngắt kết nối hiện tại. */
esp_err_t ble_conn_disconnect(void);

#ifdef __cplusplus
}
#endif

#endif /* BLE_CONN_H */
