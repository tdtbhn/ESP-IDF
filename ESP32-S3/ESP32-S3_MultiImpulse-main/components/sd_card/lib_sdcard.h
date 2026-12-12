#ifndef __LIB_SDCARD_H__
#define __LIB_SDCARD_H__

#include <string.h>
#include <sys/unistd.h>
#include <sys/stat.h>
#include <stdio.h>
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "driver/sdmmc_host.h"
#include "esp_log.h"

#define DEFAULT_SD_CLK           39
#define DEFAULT_SD_CMD           38
#define DEFAULT_SD_D0            40
#define DEFAULT_SD_SPEED_SPI     40000000 // Default SPI speed for SD card
#define DEFAULT_MAX_CHAR_SIZE    64
#define SD_MOUNT_POINT           "/sdcard"

typedef struct
{
    esp_err_t (*init)(uint32_t clk, uint32_t cmd, uint32_t d0, uint32_t speed_spi);
    esp_err_t (*mount)(void);
    esp_err_t (*unmount)(void);
    esp_err_t (*read)(const char *path, char *buffer, size_t buffer_size);
    esp_err_t (*write)(const char *path, const char *data);
    bool (*is_mounted)(void);
    esp_err_t (*get_card_info)(void);
} SDCard;

extern SDCard _SDCard;

// Function declarations
esp_err_t sdcard_init(uint32_t clk, uint32_t cmd, uint32_t d0, uint32_t speed_spi);
esp_err_t sdcard_mount(void);
esp_err_t sdcard_unmount(void);
esp_err_t sdcard_read(const char *path, char *buffer, size_t buffer_size);
esp_err_t sdcard_write(const char *path, const char *data);
bool sdcard_is_mounted(void);
esp_err_t sdcard_get_card_info(void);

#endif // __LIB_SDCARD_H__