/*
 * LCD port cho JC3248W535: AXS15231B QSPI + touch I2C + LVGL 9.
 *
 * Vì sao cần framebuffer riêng (giống Arduino_Canvas ở bản PlatformIO):
 *   Ở chế độ QSPI, AXS15231B bỏ qua RASET — driver esp_lcd_axs15231b chỉ gửi CASET
 *   rồi RAMWR (y == 0) hoặc RAMWRC (ghi tiếp). Nghĩa là chỉ ghi được các dải
 *   full-width, tuần tự từ dòng 0. LVGL partial render (vùng bất kỳ) không đẩy
 *   thẳng ra panel được.
 *
 * Luồng dữ liệu:
 *   LVGL (partial, buffer SRAM, logical 480x320)
 *     -> flush_cb: xoay theo TFT_rot + swap byte RGB565 -> framebuffer PSRAM (320x480)
 *     -> khi flush_is_last: đẩy toàn bộ framebuffer ra panel theo dải
 *        qua 2 bounce buffer SRAM (DMA), memcpy dải kế overlap với DMA dải trước.
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_axs15231b.h"
#include "board_config.h"
#include "lcd_port.h"

static const char *TAG = "lcd_port";

/* Số dòng mỗi dải khi đẩy framebuffer ra panel (TFT_res_H phải chia hết) */
#define PUSH_ROWS           32
#define PUSH_STRIPS         (TFT_res_H / PUSH_ROWS)
#define PUSH_STRIP_PIXELS   (TFT_res_W * PUSH_ROWS)

/* Số dòng (logical) của buffer vẽ LVGL */
#define LV_BUF_ROWS         40

#if (TFT_res_H % PUSH_ROWS) != 0
#error "TFT_res_H must be a multiple of PUSH_ROWS"
#endif

#if (TFT_rot == 1) || (TFT_rot == 3)
#define DISP_HOR_RES  TFT_res_H
#define DISP_VER_RES  TFT_res_W
#else
#define DISP_HOR_RES  TFT_res_W
#define DISP_VER_RES  TFT_res_H
#endif

/* Init sequence của nhà sản xuất JC3248W535 (vendor BSP).
 * Kết thúc bằng 0x29 (DISPON): esp_lcd_panel_disp_on_off() của driver
 * esp_lcd_axs15231b bị đảo nghĩa (true -> DISPOFF) nên không dùng hàm đó. */
static const axs15231b_lcd_init_cmd_t lcd_init_cmds[] = {
    {0xBB, (uint8_t[]){0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5A, 0xA5}, 8, 0},
    {0xA0, (uint8_t[]){0xC0, 0x10, 0x00, 0x02, 0x00, 0x00, 0x04, 0x3F, 0x20, 0x05, 0x3F, 0x3F, 0x00, 0x00, 0x00, 0x00, 0x00}, 17, 0},
    {0xA2, (uint8_t[]){0x30, 0x3C, 0x24, 0x14, 0xD0, 0x20, 0xFF, 0xE0, 0x40, 0x19, 0x80, 0x80, 0x80, 0x20, 0xf9, 0x10, 0x02, 0xff, 0xff, 0xF0, 0x90, 0x01, 0x32, 0xA0, 0x91, 0xE0, 0x20, 0x7F, 0xFF, 0x00, 0x5A}, 31, 0},
    {0xD0, (uint8_t[]){0xE0, 0x40, 0x51, 0x24, 0x08, 0x05, 0x10, 0x01, 0x20, 0x15, 0x42, 0xC2, 0x22, 0x22, 0xAA, 0x03, 0x10, 0x12, 0x60, 0x14, 0x1E, 0x51, 0x15, 0x00, 0x8A, 0x20, 0x00, 0x03, 0x3A, 0x12}, 30, 0},
    {0xA3, (uint8_t[]){0xA0, 0x06, 0xAa, 0x00, 0x08, 0x02, 0x0A, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x55, 0x55}, 22, 0},
    {0xC1, (uint8_t[]){0x31, 0x04, 0x02, 0x02, 0x71, 0x05, 0x24, 0x55, 0x02, 0x00, 0x41, 0x00, 0x53, 0xFF, 0xFF, 0xFF, 0x4F, 0x52, 0x00, 0x4F, 0x52, 0x00, 0x45, 0x3B, 0x0B, 0x02, 0x0d, 0x00, 0xFF, 0x40}, 30, 0},
    {0xC3, (uint8_t[]){0x00, 0x00, 0x00, 0x50, 0x03, 0x00, 0x00, 0x00, 0x01, 0x80, 0x01}, 11, 0},
    {0xC4, (uint8_t[]){0x00, 0x24, 0x33, 0x80, 0x00, 0xea, 0x64, 0x32, 0xC8, 0x64, 0xC8, 0x32, 0x90, 0x90, 0x11, 0x06, 0xDC, 0xFA, 0x00, 0x00, 0x80, 0xFE, 0x10, 0x10, 0x00, 0x0A, 0x0A, 0x44, 0x50}, 29, 0},
    {0xC5, (uint8_t[]){0x18, 0x00, 0x00, 0x03, 0xFE, 0x3A, 0x4A, 0x20, 0x30, 0x10, 0x88, 0xDE, 0x0D, 0x08, 0x0F, 0x0F, 0x01, 0x3A, 0x4A, 0x20, 0x10, 0x10, 0x00}, 23, 0},
    {0xC6, (uint8_t[]){0x05, 0x0A, 0x05, 0x0A, 0x00, 0xE0, 0x2E, 0x0B, 0x12, 0x22, 0x12, 0x22, 0x01, 0x03, 0x00, 0x3F, 0x6A, 0x18, 0xC8, 0x22}, 20, 0},
    {0xC7, (uint8_t[]){0x50, 0x32, 0x28, 0x00, 0xa2, 0x80, 0x8f, 0x00, 0x80, 0xff, 0x07, 0x11, 0x9c, 0x67, 0xff, 0x24, 0x0c, 0x0d, 0x0e, 0x0f}, 20, 0},
    {0xC9, (uint8_t[]){0x33, 0x44, 0x44, 0x01}, 4, 0},
    {0xCF, (uint8_t[]){0x2C, 0x1E, 0x88, 0x58, 0x13, 0x18, 0x56, 0x18, 0x1E, 0x68, 0x88, 0x00, 0x65, 0x09, 0x22, 0xC4, 0x0C, 0x77, 0x22, 0x44, 0xAA, 0x55, 0x08, 0x08, 0x12, 0xA0, 0x08}, 27, 0},
    {0xD5, (uint8_t[]){0x40, 0x8E, 0x8D, 0x01, 0x35, 0x04, 0x92, 0x74, 0x04, 0x92, 0x74, 0x04, 0x08, 0x6A, 0x04, 0x46, 0x03, 0x03, 0x03, 0x03, 0x82, 0x01, 0x03, 0x00, 0xE0, 0x51, 0xA1, 0x00, 0x00, 0x00}, 30, 0},
    {0xD6, (uint8_t[]){0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE, 0x93, 0x00, 0x01, 0x83, 0x07, 0x07, 0x00, 0x07, 0x07, 0x00, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x00, 0x84, 0x00, 0x20, 0x01, 0x00}, 30, 0},
    {0xD7, (uint8_t[]){0x03, 0x01, 0x0b, 0x09, 0x0f, 0x0d, 0x1E, 0x1F, 0x18, 0x1d, 0x1f, 0x19, 0x40, 0x8E, 0x04, 0x00, 0x20, 0xA0, 0x1F}, 19, 0},
    {0xD8, (uint8_t[]){0x02, 0x00, 0x0a, 0x08, 0x0e, 0x0c, 0x1E, 0x1F, 0x18, 0x1d, 0x1f, 0x19}, 12, 0},
    {0xD9, (uint8_t[]){0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F}, 12, 0},
    {0xDD, (uint8_t[]){0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F}, 12, 0},
    {0xDF, (uint8_t[]){0x44, 0x73, 0x4B, 0x69, 0x00, 0x0A, 0x02, 0x90}, 8, 0},
    {0xE0, (uint8_t[]){0x3B, 0x28, 0x10, 0x16, 0x0c, 0x06, 0x11, 0x28, 0x5c, 0x21, 0x0D, 0x35, 0x13, 0x2C, 0x33, 0x28, 0x0D}, 17, 0},
    {0xE1, (uint8_t[]){0x37, 0x28, 0x10, 0x16, 0x0b, 0x06, 0x11, 0x28, 0x5C, 0x21, 0x0D, 0x35, 0x14, 0x2C, 0x33, 0x28, 0x0F}, 17, 0},
    {0xE2, (uint8_t[]){0x3B, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x35, 0x44, 0x32, 0x0C, 0x14, 0x14, 0x36, 0x3A, 0x2F, 0x0D}, 17, 0},
    {0xE3, (uint8_t[]){0x37, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x35, 0x44, 0x32, 0x0C, 0x14, 0x14, 0x36, 0x32, 0x2F, 0x0F}, 17, 0},
    {0xE4, (uint8_t[]){0x3B, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x39, 0x44, 0x2E, 0x0C, 0x14, 0x14, 0x36, 0x3A, 0x2F, 0x0D}, 17, 0},
    {0xE5, (uint8_t[]){0x37, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x39, 0x44, 0x2E, 0x0C, 0x14, 0x14, 0x36, 0x3A, 0x2F, 0x0F}, 17, 0},
    {0xA4, (uint8_t[]){0x85, 0x85, 0x95, 0x82, 0xAF, 0xAA, 0xAA, 0x80, 0x10, 0x30, 0x40, 0x40, 0x20, 0xFF, 0x60, 0x30}, 16, 0},
    {0xA4, (uint8_t[]){0x85, 0x85, 0x95, 0x85}, 4, 0},
    {0xBB, (uint8_t[]){0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 8, 0},
    {0x13, NULL, 0, 0},
    {0x11, NULL, 0, 120},
    {0x29, NULL, 0, 20},
    {0x2C, (uint8_t[]){0x00, 0x00, 0x00, 0x00}, 4, 0},
    {0x2A, (uint8_t[]){0x00, 0x00, 0x01, 0x3F}, 4, 0},
    {0x2B, (uint8_t[]){0x00, 0x00, 0x01, 0xDF}, 4, 0},
};

static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t    s_panel;
static esp_lcd_touch_handle_t    s_touch;
static esp_lcd_panel_io_handle_t s_tp_io;

static uint16_t         *s_fb;              /* PSRAM, TFT_res_W x TFT_res_H, byte-swapped */
static uint16_t         *s_bounce[2];       /* SRAM DMA, PUSH_STRIP_PIXELS mỗi buffer    */
static SemaphoreHandle_t s_trans_done;      /* đếm số dải đã DMA xong                    */

/* ------------------------------------------------------------------ */
/*  Panel                                                               */
/* ------------------------------------------------------------------ */

static bool IRAM_ATTR on_color_trans_done(esp_lcd_panel_io_handle_t io,
                                          esp_lcd_panel_io_event_data_t *edata, void *user_ctx)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_trans_done, &woken);
    return woken == pdTRUE;
}

static esp_err_t panel_init(void)
{
    ESP_LOGI(TAG, "Init QSPI bus");
    const spi_bus_config_t buscfg = AXS15231B_PANEL_BUS_QSPI_CONFIG(
        TFT_SCK, TFT_SDA0, TFT_SDA1, TFT_SDA2, TFT_SDA3,
        PUSH_STRIP_PIXELS * sizeof(uint16_t));
    ESP_RETURN_ON_ERROR(spi_bus_initialize(TFT_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO), TAG, "spi bus");

    esp_lcd_panel_io_spi_config_t io_cfg = AXS15231B_PANEL_IO_QSPI_CONFIG(TFT_CS, on_color_trans_done, NULL);
    io_cfg.pclk_hz = TFT_PCLK_HZ;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)TFT_SPI_HOST, &io_cfg, &s_io),
                        TAG, "panel io");

    const axs15231b_vendor_config_t vendor_cfg = {
        .init_cmds      = lcd_init_cmds,
        .init_cmds_size = sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]),
        .flags = {
            .use_qspi_interface = 1,
        },
    };
    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = TFT_RST,
        .rgb_ele_order  = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config  = (void *)&vendor_cfg,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_axs15231b(s_io, &panel_cfg, &s_panel), TAG, "new panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init");
    return ESP_OK;
}

/* Đẩy toàn bộ framebuffer ra panel theo dải full-width, tuần tự từ dòng 0. */
static void panel_push_framebuffer(void)
{
    for (int i = 0; i < PUSH_STRIPS; i++) {
        uint16_t *buf = s_bounce[i & 1];
        /* draw_bitmap(i-1) đã gửi CASET ở chế độ polling => DMA dải i-2 (cùng buffer)
         * chắc chắn đã xong, ghi đè buffer này an toàn. */
        memcpy(buf, s_fb + (size_t)i * PUSH_STRIP_PIXELS, PUSH_STRIP_PIXELS * sizeof(uint16_t));
        esp_lcd_panel_draw_bitmap(s_panel, 0, i * PUSH_ROWS, TFT_res_W, (i + 1) * PUSH_ROWS, buf);
    }
    /* Chờ tất cả dải DMA xong trước khi frame sau ghi lại bounce buffer */
    for (int i = 0; i < PUSH_STRIPS; i++) {
        if (xSemaphoreTake(s_trans_done, pdMS_TO_TICKS(100)) != pdTRUE) {
            ESP_LOGW(TAG, "push timeout at strip %d", i);
            break;
        }
    }
}

/* ------------------------------------------------------------------ */
/*  Touch                                                               */
/* ------------------------------------------------------------------ */

#if TOUCH_DEBUG
static lv_obj_t *s_dbg_cross_h;
static lv_obj_t *s_dbg_cross_v;
static lv_obj_t *s_dbg_label;

/* Min/max toạ độ thô đã thấy — chạm 4 góc rồi chép vào Touch_X/Y_min/max */
static uint16_t s_raw_x_min = 0xFFFF, s_raw_x_max = 0;
static uint16_t s_raw_y_min = 0xFFFF, s_raw_y_max = 0;
static uint32_t s_i2c_err_cnt;

/* Kiểm tra chip cảm ứng có ACK trên bus không + trạng thái chân INT */
static void touch_debug_probe(i2c_master_bus_handle_t bus)
{
    esp_err_t err = i2c_master_probe(bus, Touch_ADDR, 50);
    ESP_LOGI(TAG, "[TOUCH] probe 0x%02X on SDA=%d SCL=%d: %s",
             Touch_ADDR, Touch_SDA, Touch_SCL, err == ESP_OK ? "ACK" : esp_err_to_name(err));

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "[TOUCH] scanning bus...");
        for (uint8_t a = 0x08; a < 0x78; a++) {
            if (i2c_master_probe(bus, a, 20) == ESP_OK)
                ESP_LOGW(TAG, "[TOUCH]   found device at 0x%02X", a);
        }
    }

    const gpio_config_t int_cfg = {
        .pin_bit_mask = BIT64(Touch_INT),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&int_cfg);
    ESP_LOGI(TAG, "[TOUCH] INT (GPIO%d) level = %d (idle thường = 1)", Touch_INT, gpio_get_level(Touch_INT));
}

/* Đọc thẳng 8 byte từ AXS15231B (bỏ qua esp_lcd_touch) để xem dữ liệu thô:
 *   [0] gesture  [1] số điểm  [2] event(7:6) | X[11:8]  [3] X[7:0]
 *   [4] Y[11:8]  [5] Y[7:0]   [6..7] không dùng                         */
static esp_err_t touch_debug_read_raw(uint8_t buf[8])
{
    static const uint8_t cmd[11] = {0xB5, 0xAB, 0xA5, 0x5A, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00};
    esp_err_t err = esp_lcd_panel_io_tx_param(s_tp_io, -1, cmd, sizeof(cmd));
    if (err == ESP_OK)
        err = esp_lcd_panel_io_rx_param(s_tp_io, -1, buf, 8);
    return err;
}

/* Chữ thập đỏ + nhãn toạ độ trên layer top (luôn nằm trên UI SquareLine) */
static void touch_debug_overlay_create(void)
{
    lv_obj_t *top = lv_layer_top();

    s_dbg_cross_h = lv_obj_create(top);
    lv_obj_set_size(s_dbg_cross_h, 21, 3);
    s_dbg_cross_v = lv_obj_create(top);
    lv_obj_set_size(s_dbg_cross_v, 3, 21);
    lv_obj_t *parts[] = {s_dbg_cross_h, s_dbg_cross_v};
    for (int i = 0; i < 2; i++) {
        lv_obj_remove_style_all(parts[i]);
        lv_obj_set_style_bg_color(parts[i], lv_palette_main(LV_PALETTE_RED), 0);
        lv_obj_set_style_bg_opa(parts[i], LV_OPA_COVER, 0);
        lv_obj_add_flag(parts[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(parts[i], LV_OBJ_FLAG_CLICKABLE);
    }

    s_dbg_label = lv_label_create(top);
    lv_obj_set_style_bg_color(s_dbg_label, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_dbg_label, LV_OPA_70, 0);
    lv_obj_set_style_text_color(s_dbg_label, lv_color_white(), 0);
    lv_obj_set_style_pad_all(s_dbg_label, 3, 0);
    lv_obj_align(s_dbg_label, LV_ALIGN_TOP_LEFT, 2, 2);
    lv_label_set_text(s_dbg_label, "TOUCH DEBUG: cham vao man hinh");
}

static void touch_debug_overlay_update(bool pressed, uint16_t raw_x, uint16_t raw_y,
                                       int32_t x, int32_t y)
{
    if (!s_dbg_label) return;

    if (!pressed) {
        lv_obj_add_flag(s_dbg_cross_h, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_dbg_cross_v, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    lv_obj_remove_flag(s_dbg_cross_h, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_dbg_cross_v, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(s_dbg_cross_h, x - 10, y - 1);
    lv_obj_set_pos(s_dbg_cross_v, x - 1, y - 10);
    lv_label_set_text_fmt(s_dbg_label,
                          "raw (%u, %u) -> lv (%d, %d)\n"
                          "raw X %u..%u  Y %u..%u  i2c err %u",
                          raw_x, raw_y, (int)x, (int)y,
                          s_raw_x_min, s_raw_x_max, s_raw_y_min, s_raw_y_max,
                          (unsigned)s_i2c_err_cnt);
}
#endif /* TOUCH_DEBUG */

static esp_err_t touch_init(void)
{
    i2c_master_bus_handle_t bus = NULL;
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port          = Touch_I2C_PORT,
        .sda_io_num        = Touch_SDA,
        .scl_io_num        = Touch_SCL,
        .clk_source        = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &bus), TAG, "i2c bus");

#if TOUCH_DEBUG
    touch_debug_probe(bus);
#endif

    esp_lcd_panel_io_handle_t tp_io = NULL;
    esp_lcd_panel_io_i2c_config_t tp_io_cfg = ESP_LCD_TOUCH_IO_I2C_AXS15231B_CONFIG_EX(Touch_I2C_HZ);
    tp_io_cfg.dev_addr = Touch_ADDR;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(bus, &tp_io_cfg, &tp_io), TAG, "touch io");
    s_tp_io = tp_io;

    /* Xoay / offset tự làm trong touch_read_cb (giống AXS15231B_Touch cũ),
     * nên không bật swap/mirror của esp_lcd_touch. */
    const esp_lcd_touch_config_t tp_cfg = {
        .x_max        = TFT_res_W,
        .y_max        = TFT_res_H,
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = GPIO_NUM_NC,
    };
    return esp_lcd_touch_new_i2c_axs15231b(tp_io, &tp_cfg, &s_touch);
}

static inline int32_t map_range(int32_t v, int32_t in_min, int32_t in_max, int32_t out_max)
{
    if (v < in_min) v = in_min;
    if (v > in_max) v = in_max;
    return (v - in_min) * out_max / (in_max - in_min);
}

/* Toạ độ thô (portrait, rotation 0) -> hiệu chỉnh offset -> xoay theo TFT_rot */
static void touch_map(uint16_t raw_x, uint16_t raw_y, int32_t *x, int32_t *y)
{
    const int32_t x_max = TFT_res_W - 1;
    const int32_t y_max = TFT_res_H - 1;
    int32_t rx = map_range(raw_x, Touch_X_min, Touch_X_max, x_max);
    int32_t ry = map_range(raw_y, Touch_Y_min, Touch_Y_max, y_max);

    switch (TFT_rot) {
    case 1:  *x = ry;         *y = x_max - rx; break;
    case 2:  *x = x_max - rx; *y = y_max - ry; break;
    case 3:  *x = y_max - ry; *y = rx;         break;
    default: *x = rx;         *y = ry;         break;
    }
}

#if TOUCH_DEBUG
static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    static bool     was_pressed;
    static int32_t  last_x = -100, last_y = -100;
    static uint32_t last_log_ms;
    uint8_t b[8] = {0};

    esp_err_t err = touch_debug_read_raw(b);
    if (err != ESP_OK) {
        /* Log lỗi thưa thôi, tránh ngập console */
        if ((s_i2c_err_cnt++ % 50) == 0)
            ESP_LOGE(TAG, "[TOUCH] i2c read failed: %s (count %u)", esp_err_to_name(err),
                     (unsigned)s_i2c_err_cnt);
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    uint8_t  gesture = b[0];
    uint8_t  num     = b[1];
    uint8_t  event   = b[2] >> 6;
    uint16_t raw_x   = ((uint16_t)(b[2] & 0x0F) << 8) | b[3];
    uint16_t raw_y   = ((uint16_t)(b[4] & 0x0F) << 8) | b[5];
    bool pressed = (num > 0 && num <= 2);

    if (!pressed) {
        if (was_pressed) {
            ESP_LOGI(TAG, "[TOUCH] release | raw range seen: X %u..%u  Y %u..%u",
                     s_raw_x_min, s_raw_x_max, s_raw_y_min, s_raw_y_max);
            touch_debug_overlay_update(false, 0, 0, 0, 0);
        }
        was_pressed = false;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    if (raw_x < s_raw_x_min) s_raw_x_min = raw_x;
    if (raw_x > s_raw_x_max) s_raw_x_max = raw_x;
    if (raw_y < s_raw_y_min) s_raw_y_min = raw_y;
    if (raw_y > s_raw_y_max) s_raw_y_max = raw_y;

    int32_t x, y;
    touch_map(raw_x, raw_y, &x, &y);

    /* Log khi mới chạm, hoặc khi di chuyển >= 3 px (tối đa 20 lần/s) */
    uint32_t now = lv_tick_get();
    bool moved = (LV_ABS(x - last_x) >= 3 || LV_ABS(y - last_y) >= 3);
    if (!was_pressed || (moved && now - last_log_ms >= 50)) {
        ESP_LOGI(TAG, "[TOUCH] %s raw=[%02X %02X %02X %02X %02X %02X %02X %02X] "
                      "gest=%u num=%u evt=%u  raw(%u,%u) -> lv(%d,%d)",
                 was_pressed ? "move " : "press",
                 b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
                 gesture, num, event, raw_x, raw_y, (int)x, (int)y);
        last_log_ms = now;
        last_x = x;
        last_y = y;
        touch_debug_overlay_update(true, raw_x, raw_y, x, y);
    }
    was_pressed = true;

    data->point.x = x;
    data->point.y = y;
    data->state   = LV_INDEV_STATE_PRESSED;
}
#else
static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    esp_lcd_touch_point_data_t pt;
    uint8_t cnt = 0;

    esp_lcd_touch_read_data(s_touch);
    if (esp_lcd_touch_get_data(s_touch, &pt, &cnt, 1) != ESP_OK || cnt == 0) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    int32_t x, y;
    touch_map(pt.x, pt.y, &x, &y);
    data->point.x = x;
    data->point.y = y;
    data->state   = LV_INDEV_STATE_PRESSED;
}
#endif /* TOUCH_DEBUG */

/* ------------------------------------------------------------------ */
/*  LVGL glue                                                           */
/* ------------------------------------------------------------------ */

static uint32_t tick_cb(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* Map pixel logical (lx, ly) -> index trong framebuffer vật lý (portrait) */
static inline size_t fb_index(int32_t lx, int32_t ly)
{
    switch (TFT_rot) {
    case 1:  return (size_t)lx * TFT_res_W + (TFT_res_W - 1 - ly);
    case 2:  return (size_t)(TFT_res_H - 1 - ly) * TFT_res_W + (TFT_res_W - 1 - lx);
    case 3:  return (size_t)(TFT_res_H - 1 - lx) * TFT_res_W + ly;
    default: return (size_t)ly * TFT_res_W + lx;
    }
}

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    const uint16_t *src = (const uint16_t *)px_map;
    const int32_t w = lv_area_get_width(area);

    /* Duyệt theo thứ tự dòng của framebuffer đích (PSRAM) để ghi tuần tự;
     * đọc nhảy cóc ở buffer LVGL (SRAM) rẻ hơn nhiều so với ghi nhảy cóc PSRAM.
     * Panel nhận RGB565 big-endian nên swap byte. */
    if (TFT_rot == 1 || TFT_rot == 3) {
        for (int32_t lx = area->x1; lx <= area->x2; lx++) {
            for (int32_t ly = area->y1; ly <= area->y2; ly++) {
                uint16_t c = src[(ly - area->y1) * w + (lx - area->x1)];
                s_fb[fb_index(lx, ly)] = (uint16_t)((c << 8) | (c >> 8));
            }
        }
    } else {
        for (int32_t ly = area->y1; ly <= area->y2; ly++) {
            for (int32_t lx = area->x1; lx <= area->x2; lx++) {
                uint16_t c = *src++;
                s_fb[fb_index(lx, ly)] = (uint16_t)((c << 8) | (c >> 8));
            }
        }
    }

    if (lv_display_flush_is_last(disp)) {
        panel_push_framebuffer();
    }
    lv_display_flush_ready(disp);
}

void lcd_port_backlight(bool on)
{
    gpio_set_level(TFT_BL, on ? 1 : 0);
}

esp_err_t lcd_port_init(void)
{
    const gpio_config_t bl_cfg = {
        .pin_bit_mask = BIT64(TFT_BL),
        .mode         = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&bl_cfg), TAG, "backlight gpio");
    lcd_port_backlight(false);

    s_trans_done = xSemaphoreCreateCounting(PUSH_STRIPS, 0);
    s_fb = heap_caps_calloc(TFT_res_W * TFT_res_H, sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    for (int i = 0; i < 2; i++) {
        s_bounce[i] = heap_caps_malloc(PUSH_STRIP_PIXELS * sizeof(uint16_t),
                                       MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    }
    size_t lv_buf_bytes = DISP_HOR_RES * LV_BUF_ROWS * sizeof(uint16_t);
    void *lv_buf = heap_caps_malloc(lv_buf_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(s_trans_done && s_fb && s_bounce[0] && s_bounce[1] && lv_buf,
                        ESP_ERR_NO_MEM, TAG, "buffer alloc failed");

    ESP_RETURN_ON_ERROR(panel_init(), TAG, "panel");
    panel_push_framebuffer();   /* xoá màn hình (fb = 0 = đen) trước khi bật đèn nền */
    lcd_port_backlight(true);

    ESP_RETURN_ON_ERROR(touch_init(), TAG, "touch");

    lv_init();
    lv_tick_set_cb(tick_cb);

    lv_display_t *disp = lv_display_create(DISP_HOR_RES, DISP_VER_RES);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(disp, flush_cb);
    lv_display_set_buffers(disp, lv_buf, NULL, lv_buf_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);

    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(indev, disp);
    lv_indev_set_read_cb(indev, touch_read_cb);

#if TOUCH_DEBUG
    touch_debug_overlay_create();
    ESP_LOGW(TAG, "[TOUCH] debug mode ON (TOUCH_DEBUG trong board_config.h)");
#endif

    ESP_LOGI(TAG, "LCD ready: %dx%d (rot %d)", DISP_HOR_RES, DISP_VER_RES, TFT_rot);
    return ESP_OK;
}
