/*
 * Board: Guition JC3248W535 (ESP32-S3-N16R8, AXS15231B 3.5" QSPI 320x480 + cảm ứng I2C)
 * Gộp từ pincfg.h + dispcfg.h của project PlatformIO cũ.
 */
#pragma once

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "driver/i2c_master.h"

/* ---------------- Display module (QSPI) ---------------- */
#define TFT_BL GPIO_NUM_1
#define TFT_CS GPIO_NUM_45
#define TFT_SCK GPIO_NUM_47
#define TFT_SDA0 GPIO_NUM_21
#define TFT_SDA1 GPIO_NUM_48
#define TFT_SDA2 GPIO_NUM_40
#define TFT_SDA3 GPIO_NUM_39
#define TFT_RST GPIO_NUM_NC

#define TFT_SPI_HOST SPI2_HOST
#define TFT_PCLK_HZ (40 * 1000 * 1000)

/* ---------------- Touch module (I2C) ---------------- */
#define Touch_SDA GPIO_NUM_4
#define Touch_SCL GPIO_NUM_8
#define Touch_INT GPIO_NUM_3
#define Touch_ADDR 0x3B
#define Touch_I2C_PORT I2C_NUM_0
#define Touch_I2C_HZ 400000

/* 1 = debug cảm ứng: probe I2C lúc khởi động, log byte thô / toạ độ mỗi lần
 *     chạm, ghi min/max toạ độ thô để hiệu chỉnh, vẽ chữ thập + toạ độ lên màn hình.
 * 0 = chạy bình thường. */
#define TOUCH_DEBUG 0

/* ---------------- Display geometry ----------------
 * TFT_res_W/H là kích thước vật lý (portrait) của panel.
 * TFT_rot giống Arduino_GFX: 0 = 0°, 1 = 90°, 2 = 180°, 3 = 270°.
 * Với rot 1/3 LVGL làm việc ở 480x320 (landscape) — khớp UI SquareLine.
 */
#define TFT_rot 3
#define TFT_res_W 320
#define TFT_res_H 480

/* Touch offsets (đo ở rotation = 0) */
#define Touch_X_min 0
#define Touch_X_max 320
#define Touch_Y_min 0
#define Touch_Y_max 480
