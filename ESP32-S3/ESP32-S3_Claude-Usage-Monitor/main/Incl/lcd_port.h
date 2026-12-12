/*
 * LCD port: AXS15231B (QSPI) + touch AXS15231B (I2C) + LVGL 9 glue.
 *
 * Thay thế Arduino_ESP32QSPI + Arduino_AXS15231B + Arduino_Canvas + AXS15231B_Touch
 * của project PlatformIO cũ.
 */
#pragma once

#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C"
{
#endif

    /**
     * @brief Khởi tạo panel, touch, LVGL display + input device.
     *
     * Phải gọi từ task sẽ chạy lv_timer_handler() (LVGL không thread-safe).
     * Sau khi trả về, lv_display_get_default() là màn hình đã xoay theo TFT_rot.
     */
    esp_err_t lcd_port_init(void);

    /** @brief Bật / tắt đèn nền. */
    void lcd_port_backlight(bool on);

#ifdef __cplusplus
}
#endif
