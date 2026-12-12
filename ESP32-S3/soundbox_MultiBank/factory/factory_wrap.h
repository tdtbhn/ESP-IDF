
/**
 * @brief file này chứa các API bọc, giúp chuyển đổi qua các SDK khác nhau.
 */
#ifndef FACTORY_WRAP_H
#define FACTORY_WRAP_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef ESP_PLATFORM
    #include "esp_log.h"
    #define fac_wrap_log_e(tag, fmt, ...) ESP_LOGE(tag, fmt, ##__VA_ARGS__)
    #define fac_wrap_log_w(tag, fmt, ...) ESP_LOGW(tag, fmt, ##__VA_ARGS__)
    #define fac_wrap_log_i(tag, fmt, ...) ESP_LOGI(tag, fmt, ##__VA_ARGS__)
#else
    #include <stdio.h>
    #define fac_wrap_log_e(tag, fmt, ...) printf("[E][%s] " fmt "\r\n", tag, ##__VA_ARGS__)
    #define fac_wrap_log_w(tag, fmt, ...) printf("[W][%s] " fmt "\r\n", tag, ##__VA_ARGS__)
    #define fac_wrap_log_i(tag, fmt, ...) printf("[I][%s] " fmt "\r\n", tag, ##__VA_ARGS__)
#endif

//OS và task
bool fac_wrap_task_create(
    void (*task_func)(void*), //con trỏ hàm kiểu task_func nhận tham số là void* và trả về kiểu dữ liệu là void, trỏ đến 1 hàm có dạng: void my_func (void *arg)
    const char* name,
    uint32_t stack_size,
    uint32_t priority
);

void fac_wrap_delay_ms(uint32_t ms);

//Lấy thời gian hiện tại của hệ thống (Tính bằng milliseconds)
uint64_t fac_wrap_get_time_ms(void);

int fac_wrap_serial_init(void);//0 nếu thành công, < 0 nếu lỗi

/**
 * @brief Đọc dữ liệu từ cổng Serial
 * @param buf Buffer chứa dữ liệu đọc được
 * @param max_len Kích thước tối đa có thể đọc
 * @param timeout_ms Thời gian chờ tối đa
 * @return Số lượng bytes thực tế đọc được
 */
int fac_wrap_serial_read(uint8_t *buf, uint32_t max_len, uint32_t timeout_ms);

/**
 * @brief Ghi dữ liệu ra cổng Serial
 * @param buf Buffer chứa dữ liệu cần ghi
 * @param len Số lượng bytes cần ghi
 */
void fac_wrap_serial_write(const uint8_t *buf, uint32_t len);


//GIAO TIẾP HỆ THỐNG & NGOẠI VI (SYSTEM, FS, AUDIO, LED...)
void fac_wrap_system_reset(void);
void fac_wrap_system_poweroff(void);
bool fac_wrap_fs_flag_exists(const char *path); // Kiểm tra cờ file tồn tại không
bool fac_wrap_fs_flag_remove(const char *path); // Xóa cờ file

// Thiết bị
int  fac_wrap_get_battery_percent(void);
bool fac_wrap_is_battery_charging(void);
void fac_wrap_led_control(int color_code);      // 0:Off, 1:Red, 2:Green, 3:Blue
bool fac_wrap_audio_play(const char* filepath);
void fac_wrap_audio_stop(void);

// Mạng
bool fac_wrap_wifi_test(const char* ssid, const char* pwd, uint32_t timeout_ms);
bool fac_wrap_wifi_get_csq(int *csq_out);
void fac_wrap_wifi_close_test(void);

void fac_wrap_get_app_version(char *buf, size_t max_len);
void* fac_wrap_malloc(size_t size);
void fac_wrap_free(void *ptr);

int fac_wrap_fs_write_binary(const char *filename, uint32_t offset, const uint8_t *data, uint32_t len);
long fac_wrap_fs_get_size(const char *path);
bool fac_wrap_fs_open_read(const char *path);
int fac_wrap_fs_read_chunk(char *buf, size_t max_len);
void fac_wrap_fs_close(void);

bool fac_wrap_sn_set(const char *sn);
bool fac_wrap_sn_get(char *buf, size_t max_len);

#endif 
