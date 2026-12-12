#ifndef _OLED_DRIVER_H_
#define _OLED_DRIVER_H_

#include "ssd1306.h"
#include "stdint.h"

/**
 * @brief OLED Driver Structure with Function Pointers
 */
typedef struct
{
    // Drawing functions
    void (*draw_char)(ssd1306_handle_t dev, uint8_t x, uint8_t y, uint8_t ch, uint8_t size, uint8_t mode);
    void (*draw_string)(ssd1306_handle_t dev, uint8_t x, uint8_t y, const uint8_t *str, uint8_t size, uint8_t mode);
    void (*draw_num)(ssd1306_handle_t dev, uint8_t x, uint8_t y, uint32_t num, uint8_t len, uint8_t size);
    void (*draw_1616char)(ssd1306_handle_t dev, uint8_t x, uint8_t y, uint8_t ch);
    void (*draw_3216char)(ssd1306_handle_t dev, uint8_t x, uint8_t y, uint8_t ch);
    void (*draw_bitmap)(ssd1306_handle_t dev, uint8_t x, uint8_t y, const uint8_t *bmp, uint8_t width, uint8_t height);
    void (*fill_point)(ssd1306_handle_t dev, uint8_t x, uint8_t y, uint8_t point);
    void (*fill_rectangle)(ssd1306_handle_t dev, uint8_t x1, uint8_t y1, uint8_t x2, uint8_t y2, uint8_t dot);

    // Screen control functions
    void (*clear_screen)(ssd1306_handle_t dev, uint8_t fill);
    esp_err_t (*refresh_gram)(ssd1306_handle_t dev);
    esp_err_t (*init)(ssd1306_handle_t dev);
} oled_driver_t;

/**
 * @brief Get OLED Driver with Function Pointers
 * @return oled_driver_t structure containing all function pointers
 */
oled_driver_t *Oled_GetDriver(void);

#endif // _OLED_DRIVER_H_
