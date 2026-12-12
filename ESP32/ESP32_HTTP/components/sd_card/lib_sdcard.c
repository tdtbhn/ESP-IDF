#include "lib_sdcard.h"

static const char *TAG = "SD_CARD";
static sdmmc_host_t host;
static sdmmc_slot_config_t slot_config;
static sdmmc_card_t *card = NULL;
static bool is_card_mounted = false;

// Function declarations
esp_err_t sdcard_init(uint32_t clk, uint32_t cmd, uint32_t d0, uint32_t speed_spi);
esp_err_t sdcard_mount(void);
esp_err_t sdcard_unmount(void);
esp_err_t sdcard_read(const char *path, char *buffer, size_t buffer_size);
esp_err_t sdcard_write(const char *path, const char *data);
bool sdcard_is_mounted(void);
esp_err_t sdcard_get_card_info(void);

/**
 * @brief SD Card Library Instance
 * 
 */
SDCard _SDCard = 
{
    .init = sdcard_init,
    .mount = sdcard_mount,
    .unmount = sdcard_unmount,
    .read = sdcard_read,
    .write = sdcard_write,
    .is_mounted = sdcard_is_mounted,
    .get_card_info = sdcard_get_card_info
};


/**
 * @brief  Initialize the SD card with specified parameters.
 * 
 * @param clk -> GPIO number for CLK signal
 * @param cmd -> GPIO number for CMD signal
 * @param d0 -> GPIO number for D0 signal
 * @param speed_spi -> SPI speed in Hz
 * @return esp_err_t -> ESP_OK on success, error code on failure.
 */
esp_err_t sdcard_init(uint32_t clk, uint32_t cmd, uint32_t d0, uint32_t speed_spi)
{
    ESP_LOGI(TAG, "Initializing SD card");
    
    host = (sdmmc_host_t)SDMMC_HOST_DEFAULT();
    host.max_freq_khz = speed_spi / 1000; // Convert to kHz
    
    slot_config = (sdmmc_slot_config_t)SDMMC_SLOT_CONFIG_DEFAULT();
    slot_config.width = 1;
    slot_config.clk = clk;
    slot_config.cmd = cmd;
    slot_config.d0 = d0;
    slot_config.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    
    ESP_LOGI(TAG, "SD card initialized with CLK=%lu, CMD=%lu, D0=%lu", clk, cmd, d0);
    return ESP_OK;
}

/**
 * @brief Mount the SD card and initialize the filesystem.
 * 
 * @return esp_err_t -> ESP_OK on success, error code on failure.   
 */
esp_err_t sdcard_mount(void)
{
    if (is_card_mounted) {
        ESP_LOGW(TAG, "SD card is already mounted");
        return ESP_OK;
    }
    
    esp_vfs_fat_sdmmc_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 5,
        .allocation_unit_size = 16 * 1024
    };

    ESP_LOGI(TAG, "Mounting filesystem");
    esp_err_t ret = esp_vfs_fat_sdmmc_mount(SD_MOUNT_POINT, &host, &slot_config, &mount_config, &card);
    
    if (ret != ESP_OK) {
        if (ret == ESP_FAIL) {
            ESP_LOGE(TAG, "Failed to mount filesystem. Card may need formatting.");
        } else {
            ESP_LOGE(TAG, "Failed to initialize the card (%s). Check SD card connections.", esp_err_to_name(ret));
        }
        return ret;
    }

    is_card_mounted = true;
    ESP_LOGI(TAG, "SD card mounted successfully");
    return ESP_OK;
}


/**
 * @brief Unmount the SD card and release resources.
 * 
 * @return esp_err_t -> ESP_OK on success, error code on failure.
 */
esp_err_t sdcard_unmount(void)
{
    if (!is_card_mounted) {
        ESP_LOGW(TAG, "SD card is not mounted");
        return ESP_OK;
    }
    
    esp_err_t ret = esp_vfs_fat_sdcard_unmount(SD_MOUNT_POINT, card);
    if (ret == ESP_OK) {
        is_card_mounted = false;
        card = NULL;
        ESP_LOGI(TAG, "SD card unmounted successfully");
    } else {
        ESP_LOGE(TAG, "Failed to unmount SD card: %s", esp_err_to_name(ret));
    }
    
    return ret;
}

/**
 * @brief Read data from a file on the SD card.
 * 
 * @param path -> Path to the file to read
 * @param buffer -> Buffer to store the read data
 * @param buffer_size -> Size of the buffer
 * @return esp_err_t -> ESP_OK on success, error code on failure
 */
esp_err_t sdcard_read(const char *path, char *buffer, size_t buffer_size)
{
    if (!is_card_mounted) {
        ESP_LOGE(TAG, "SD card is not mounted");
        return ESP_ERR_INVALID_STATE;
    }
    
    ESP_LOGI(TAG, "Reading file %s", path);
    FILE *f = fopen(path, "r");
    if (f == NULL) {
        ESP_LOGE(TAG, "Failed to open file for reading: %s", path);
        return ESP_FAIL;
    }
    
    if (fgets(buffer, buffer_size, f) == NULL) {
        ESP_LOGE(TAG, "Failed to read from file: %s", path);
        fclose(f);
        return ESP_FAIL;
    }
    
    fclose(f);
    
    // Remove newline character if present
    char *pos = strchr(buffer, '\n');
    if (pos) {
        *pos = '\0';
    }
    
    ESP_LOGI(TAG, "Read from file: '%s'", buffer);
    return ESP_OK;
}


/**
 * @brief Write data to a file on the SD card.
 * 
 * @param path -> Path to the file to write
 * @param data -> Data to write to the file
 * @return esp_err_t -> ESP_OK on success, error code on failure
 */
esp_err_t sdcard_write(const char *path, const char *data)
{
    if (!is_card_mounted) {
        ESP_LOGE(TAG, "SD card is not mounted");
        return ESP_ERR_INVALID_STATE;
    }
    
    ESP_LOGI(TAG, "Writing to file %s", path);
    FILE *f = fopen(path, "w");
    if (f == NULL) {
        ESP_LOGE(TAG, "Failed to open file for writing: %s", path);
        return ESP_FAIL;
    }
    
    fprintf(f, "%s", data);
    fclose(f);
    ESP_LOGI(TAG, "File written successfully");
    
    return ESP_OK;
}

/**
 * @brief Check if the SD card is currently mounted.
 * 
 * @return bool -> true if mounted, false otherwise
 */
bool sdcard_is_mounted(void)
{
    return is_card_mounted;
}


/**
 * @brief Get and print information about the SD card.
 * 
 * @return esp_err_t -> ESP_OK on success, error code on failure
 */
esp_err_t sdcard_get_card_info(void)
{
    if (!is_card_mounted || card == NULL) {
        ESP_LOGE(TAG, "SD card is not mounted or card info unavailable");
        return ESP_ERR_INVALID_STATE;
    }
    
    sdmmc_card_print_info(stdout, card);
    return ESP_OK;
}

/**
 * @brief function to delete a file from the SD card
 * @param path 
 * @return esp_err_t 
 */
esp_err_t delete_file(const char *path)
{
    if (!is_card_mounted) {
        ESP_LOGE(TAG, "SD card is not mounted");
        return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGI(TAG, "Deleting file %s", path);
    int ret = unlink(path);
    if (ret == 0) {
        ESP_LOGI(TAG, "File deleted successfully");
        return ESP_OK;
    } else {
        ESP_LOGE(TAG, "Failed to delete file: %s", path);
        return ESP_FAIL;
    }
}