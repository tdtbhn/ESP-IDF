#include <stdio.h>
#include <string.h>
#include <sys/unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "lib_SDCard.h"

#if SOC_SDMMC_IO_POWER_EXTERNAL
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#endif

#define TAG "SDCard"
#define MOUNT_POINT "/sdcard"
#define MAX_CHAR_SIZE 256

// Default pin assignments
#define DEFAULT_PIN_NUM_MISO GPIO_NUM_13
#define DEFAULT_PIN_NUM_MOSI GPIO_NUM_11
#define DEFAULT_PIN_NUM_CLK GPIO_NUM_12
#define DEFAULT_PIN_NUM_CS GPIO_NUM_10

// Global variables
static sdmmc_card_t *g_card = NULL;
static bool g_is_mounted = false;
static sdmmc_host_t g_host;
#if CONFIG_EXAMPLE_SD_PWR_CTRL_LDO_INTERNAL_IO
static sd_pwr_ctrl_handle_t g_pwr_ctrl_handle = NULL;
#endif

static esp_err_t sdcard_init(const sdcard_config_t *config);
/**
 * @brief Get default SD card configuration
 */
static sdcard_config_t sdcard_get_default_config(void)
{
    return (sdcard_config_t){
        .miso_pin = DEFAULT_PIN_NUM_MISO,
        .mosi_pin = DEFAULT_PIN_NUM_MOSI,
        .clk_pin = DEFAULT_PIN_NUM_CLK,
        .cs_pin = DEFAULT_PIN_NUM_CS,
        // .max_freq_khz = 20000,
        .max_freq_khz = SDMMC_FREQ_PROBING,
        .format_if_mount_failed = false,
        .max_files = 5,
        .allocation_unit_size = 16 * 1024};
}

esp_err_t sdcard_init_default(void)
{
    sdcard_config_t config = sdcard_get_default_config();
    return sdcard_init(&config);
}

esp_err_t sdcard_init(const sdcard_config_t *config)
{
    if (config == NULL)
    {
        ESP_LOGE(TAG, "Invalid config");
        return ESP_FAIL;
    }

    esp_err_t ret;

    ESP_LOGI(TAG, "Initializing SD card");
    ESP_LOGI(TAG, "Using SPI peripheral");
    ESP_LOGI(TAG, "Pin configuration - MISO: %d, MOSI: %d, CLK: %d, CS: %d",
             config->miso_pin, config->mosi_pin, config->clk_pin, config->cs_pin);
    g_host = (sdmmc_host_t)SDSPI_HOST_DEFAULT();
    g_host.max_freq_khz = config->max_freq_khz;

#if CONFIG_EXAMPLE_SD_PWR_CTRL_LDO_INTERNAL_IO
    sd_pwr_ctrl_ldo_config_t ldo_config = {
        .ldo_chan_id = CONFIG_EXAMPLE_SD_PWR_CTRL_LDO_IO_ID,
    };

    ret = sd_pwr_ctrl_new_on_chip_ldo(&ldo_config, &g_pwr_ctrl_handle);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to create on-chip LDO power control driver");
        return ESP_FAIL;
    }
    g_host.pwr_ctrl_handle = g_pwr_ctrl_handle;
#endif

    // Configure SPI bus
    spi_bus_config_t bus_cfg = {
        .mosi_io_num = config->mosi_pin,
        .miso_io_num = config->miso_pin,
        .sclk_io_num = config->clk_pin,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4000,
    };

    ret = spi_bus_initialize(g_host.slot, &bus_cfg, SDSPI_DEFAULT_DMA);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to initialize SPI bus");
        return ESP_FAIL;
    }

    // Configure SDSPI device
    sdspi_device_config_t slot_config = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_config.gpio_cs = config->cs_pin;
    slot_config.host_id = g_host.slot;

    // Mount filesystem
    esp_vfs_fat_sdmmc_mount_config_t mount_config = {
        .format_if_mount_failed = config->format_if_mount_failed,
        .max_files = config->max_files,
        .allocation_unit_size = config->allocation_unit_size};

    ret = esp_vfs_fat_sdspi_mount(MOUNT_POINT, &g_host, &slot_config, &mount_config, &g_card);

    if (ret != ESP_OK)
    {
        if (ret == ESP_FAIL)
        {
            ESP_LOGE(TAG, "Failed to mount filesystem");
        }
        else
        {
            ESP_LOGE(TAG, "Failed to initialize card (%s)", esp_err_to_name(ret));
        }
        return ESP_FAIL;
    }

    g_is_mounted = true;
    ESP_LOGI(TAG, "SD card initialized and mounted successfully");

    // Print card info
    sdmmc_card_print_info(stdout, g_card);

    return ESP_OK;
}

esp_err_t sdcard_get_info(sdcard_info_t *info)
{
    if (info == NULL || g_card == NULL)
    {
        ESP_LOGE(TAG, "Invalid parameter or card not initialized");
        return ESP_FAIL;
    }

    strncpy(info->name, (const char *)g_card->cid.name, sizeof(info->name) - 1);
    info->name[sizeof(info->name) - 1] = '\0';
    info->serial = g_card->cid.serial;
    info->oem_id = g_card->cid.oem_id;
    info->mfg_id = g_card->cid.mfg_id;
    info->capacity = (uint32_t)(g_card->csd.capacity / (1024 * 1024)); // in MB
    info->sector_size = g_card->csd.sector_size;
    info->block_size = 512;

    return ESP_OK;
}

esp_err_t sdcard_mount(void)
{
    if (g_is_mounted)
    {
        ESP_LOGW(TAG, "SD card is already mounted");
        return ESP_OK;
    }

    if (g_card == NULL)
    {
        ESP_LOGE(TAG, "SD card not initialized. Call sdcard_init first");
        return ESP_FAIL;
    }

    g_is_mounted = true;
    ESP_LOGI(TAG, "SD card mounted");
    return ESP_OK;
}

esp_err_t sdcard_unmount(void)
{
    if (!g_is_mounted || g_card == NULL)
    {
        ESP_LOGW(TAG, "SD card not mounted");
        return ESP_OK;
    }

    esp_err_t ret = esp_vfs_fat_sdcard_unmount(MOUNT_POINT, g_card);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to unmount SD card");
        return ESP_FAIL;
    }

    // Free SPI bus
    spi_bus_free(g_host.slot);

#if CONFIG_EXAMPLE_SD_PWR_CTRL_LDO_INTERNAL_IO
    if (g_pwr_ctrl_handle != NULL)
    {
        ret = sd_pwr_ctrl_del_on_chip_ldo(g_pwr_ctrl_handle);
        if (ret != ESP_OK)
        {
            ESP_LOGE(TAG, "Failed to delete on-chip LDO power control driver");
            return ESP_FAIL;
        }
        g_pwr_ctrl_handle = NULL;
    }
#endif

    g_is_mounted = false;
    g_card = NULL;
    ESP_LOGI(TAG, "SD card unmounted");

    return ESP_OK;
}

esp_err_t sdcard_create_file(const char *filename, const char *data, size_t len)
{
    if (!g_is_mounted || filename == NULL || data == NULL)
    {
        ESP_LOGE(TAG, "Invalid parameter or SD card not mounted");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Creating file: %s", filename);
    FILE *f = fopen(filename, "w");
    if (f == NULL)
    {
        ESP_LOGE(TAG, "Failed to create file");
        return ESP_FAIL;
    }

    size_t written = fwrite(data, 1, len, f);
    fclose(f);

    if (written != len)
    {
        ESP_LOGE(TAG, "Failed to write all data to file");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "File created successfully");
    return ESP_OK;
}

esp_err_t sdcard_write_file(const char *filename, const char *data, size_t len, bool append)
{
    if (!g_is_mounted || filename == NULL || data == NULL)
    {
        ESP_LOGE(TAG, "Invalid parameter or SD card not mounted");
        return ESP_FAIL;
    }

    const char *mode = append ? "a" : "w";
    ESP_LOGI(TAG, "Writing to file: %s (append: %s)", filename, append ? "true" : "false");

    FILE *f = fopen(filename, mode);
    if (f == NULL)
    {
        ESP_LOGE(TAG, "Failed to open file for writing");
        return ESP_FAIL;
    }

    size_t written = fwrite(data, 1, len, f);
    fclose(f);

    if (written != len)
    {
        ESP_LOGE(TAG, "Failed to write all data to file");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Data written successfully");
    return ESP_OK;
}

esp_err_t sdcard_read_file(const char *filename, char *buffer, size_t len, size_t *bytes_read)
{
    if (!g_is_mounted || filename == NULL || buffer == NULL)
    {
        ESP_LOGE(TAG, "Invalid parameter or SD card not mounted");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Reading file: %s", filename);
    FILE *f = fopen(filename, "r");
    if (f == NULL)
    {
        ESP_LOGE(TAG, "Failed to open file for reading");
        return ESP_FAIL;
    }

    size_t read_bytes = fread(buffer, 1, len - 1, f);
    buffer[read_bytes] = '\0';
    fclose(f);

    if (bytes_read != NULL)
    {
        *bytes_read = read_bytes;
    }

    ESP_LOGI(TAG, "Read %zu bytes from file", read_bytes);
    return ESP_OK;
}

esp_err_t sdcard_delete_file(const char *filename)
{
    if (!g_is_mounted || filename == NULL)
    {
        ESP_LOGE(TAG, "Invalid parameter or SD card not mounted");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Deleting file: %s", filename);
    if (unlink(filename) != 0)
    {
        ESP_LOGE(TAG, "Failed to delete file");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "File deleted successfully");
    return ESP_OK;
}

esp_err_t sdcard_rename_file(const char *old_filename, const char *new_filename)
{
    if (!g_is_mounted || old_filename == NULL || new_filename == NULL)
    {
        ESP_LOGE(TAG, "Invalid parameter or SD card not mounted");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Renaming file: %s -> %s", old_filename, new_filename);

    // Delete destination file if it exists
    struct stat st;
    if (stat(new_filename, &st) == 0)
    {
        unlink(new_filename);
    }

    if (rename(old_filename, new_filename) != 0)
    {
        ESP_LOGE(TAG, "Failed to rename file");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "File renamed successfully");
    return ESP_OK;
}

esp_err_t sdcard_list_files(const char *path)
{
    if (!g_is_mounted || path == NULL)
    {
        ESP_LOGE(TAG, "Invalid parameter or SD card not mounted");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Listing files in: %s", path);
    DIR *dir = opendir(path);
    if (dir == NULL)
    {
        ESP_LOGE(TAG, "Failed to open directory");
        return ESP_FAIL;
    }

    struct dirent *entry;
    int file_count = 0;
    while ((entry = readdir(dir)) != NULL)
    {
        if (entry->d_type == DT_REG)
        {
            ESP_LOGI(TAG, "  File: %s", entry->d_name);
            file_count++;
        }
        else if (entry->d_type == DT_DIR)
        {
            ESP_LOGI(TAG, "  Dir:  %s/", entry->d_name);
        }
    }
    closedir(dir);

    ESP_LOGI(TAG, "Total files: %d", file_count);
    return ESP_OK;
}

bool sdcard_file_exists(const char *filename)
{
    if (!g_is_mounted || filename == NULL)
    {
        return false;
    }

    struct stat st;
    return stat(filename, &st) == 0;
}

esp_err_t sdcard_get_file_size(const char *filename, uint32_t *size)
{
    if (!g_is_mounted || filename == NULL || size == NULL)
    {
        ESP_LOGE(TAG, "Invalid parameter or SD card not mounted");
        return ESP_FAIL;
    }

    struct stat st;
    if (stat(filename, &st) != 0)
    {
        ESP_LOGE(TAG, "Failed to get file size");
        return ESP_FAIL;
    }

    *size = (uint32_t)st.st_size;
    ESP_LOGI(TAG, "File size: %lu bytes", *size);
    return ESP_OK;
}

esp_err_t sdcard_format(void)
{
    if (!g_is_mounted || g_card == NULL)
    {
        ESP_LOGE(TAG, "SD card not mounted");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Formatting SD card");
    esp_err_t ret = esp_vfs_fat_sdcard_format(MOUNT_POINT, g_card);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to format SD card (%s)", esp_err_to_name(ret));
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "SD card formatted successfully");
    return ESP_OK;
}

const char *sdcard_get_mount_point(void)
{
    return MOUNT_POINT;
}

SDCard sdcard =
    {
        .sdcard_init_default = sdcard_init_default,
        .sdcard_init = sdcard_init,
        .sdcard_get_info = sdcard_get_info,
        .sdcard_mount = sdcard_mount,
        .sdcard_unmount = sdcard_unmount,
        .sdcard_create_file = sdcard_create_file,
        .sdcard_write_file = sdcard_write_file,
        .sdcard_read_file = sdcard_read_file,
        .sdcard_delete_file = sdcard_delete_file,
        .sdcard_rename_file = sdcard_rename_file,
        .sdcard_list_files = sdcard_list_files,
        .sdcard_file_exists = sdcard_file_exists,
        .sdcard_get_file_size = sdcard_get_file_size,
        .sdcard_format = sdcard_format,
        .sdcard_get_mount_point = sdcard_get_mount_point};