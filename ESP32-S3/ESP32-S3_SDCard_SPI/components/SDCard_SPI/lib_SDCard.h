#ifndef LIB_SDCARD_H
#define LIB_SDCARD_H

#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief SD Card Configuration Structure
 */
typedef struct {
    int miso_pin;
    int mosi_pin;
    int clk_pin;
    int cs_pin;
    uint32_t max_freq_khz;
    bool format_if_mount_failed;
    uint16_t max_files;
    uint32_t allocation_unit_size;
} sdcard_config_t;

/**
 * @brief SD Card Information Structure
 */
typedef struct {
    char name[32];
    uint32_t serial;
    uint16_t oem_id;
    uint8_t mfg_id;
    uint32_t capacity;
    uint32_t sector_size;
    uint32_t block_size;
} sdcard_info_t;

typedef struct 
{

/**
 * @brief Initialize SD card with default configuration
 * 
 * Default pins:
 * - MISO: GPIO 13
 * - MOSI: GPIO 11
 * - CLK:  GPIO 12
 * - CS:   GPIO 10
 * 
 * @return ESP_OK on success, ESP_FAIL on failure
 */
esp_err_t (*sdcard_init_default)(void);

/**
 * @brief Initialize SD card with custom configuration
 * 
 * @param config Pointer to SD card configuration
 * @return ESP_OK on success, ESP_FAIL on failure
 */
esp_err_t (*sdcard_init)(const sdcard_config_t *config);

/**
 * @brief Get SD card information
 * 
 * @param info Pointer to SD card info structure to be filled
 * @return ESP_OK on success, ESP_FAIL on failure
 */
esp_err_t (*sdcard_get_info)(sdcard_info_t *info);

/**
 * @brief Mount SD card filesystem
 * 
 * @return ESP_OK on success, ESP_FAIL on failure
 */
esp_err_t (*sdcard_mount)(void);

/**
 * @brief Unmount SD card filesystem
 * 
 * @return ESP_OK on success, ESP_FAIL on failure
 */
esp_err_t (*sdcard_unmount)(void);

/**
 * @brief Create a file and write data to it
 * 
 * @param filename Full path filename (e.g., "/sdcard/file.txt")
 * @param data Data to write to file
 * @param len Length of data
 * @return ESP_OK on success, ESP_FAIL on failure
 */
esp_err_t (*sdcard_create_file)(const char *filename, const char *data, size_t len);

/**
 * @brief Write data to an existing file
 * 
 * @param filename Full path filename (e.g., "/sdcard/file.txt")
 * @param data Data to write
 * @param len Length of data
 * @param append If true, append to file; if false, overwrite file
 * @return ESP_OK on success, ESP_FAIL on failure
 */
esp_err_t (*sdcard_write_file)(const char *filename, const char *data, size_t len, bool append);

/**
 * @brief Read data from a file
 * 
 * @param filename Full path filename (e.g., "/sdcard/file.txt")
 * @param buffer Buffer to store read data
 * @param len Maximum bytes to read
 * @param bytes_read Pointer to variable that will store actual bytes read
 * @return ESP_OK on success, ESP_FAIL on failure
 */
esp_err_t (*sdcard_read_file)(const char *filename, char *buffer, size_t len, size_t *bytes_read);

/**
 * @brief Delete a file from SD card
 * 
 * @param filename Full path filename (e.g., "/sdcard/file.txt")
 * @return ESP_OK on success, ESP_FAIL on failure
 */
esp_err_t (*sdcard_delete_file)(const char *filename);

/**
 * @brief Rename a file on SD card
 * 
 * @param old_filename Old filename (e.g., "/sdcard/old.txt")
 * @param new_filename New filename (e.g., "/sdcard/new.txt")
 * @return ESP_OK on success, ESP_FAIL on failure
 */
esp_err_t (*sdcard_rename_file)(const char *old_filename, const char *new_filename);

/**
 * @brief List files in a directory
 * 
 * @param path Directory path (e.g., "/sdcard")
 * @return ESP_OK on success, ESP_FAIL on failure
 */
esp_err_t (*sdcard_list_files)(const char *path);

/**
 * @brief Check if file exists
 * 
 * @param filename Full path filename (e.g., "/sdcard/file.txt")
 * @return true if file exists, false otherwise
 */
bool (*sdcard_file_exists)(const char *filename);

/**
 * @brief Get file size
 * 
 * @param filename Full path filename (e.g., "/sdcard/file.txt")
 * @param size Pointer to variable that will store file size
 * @return ESP_OK on success, ESP_FAIL on failure
 */
esp_err_t (*sdcard_get_file_size)(const char *filename, uint32_t *size);

/**
 * @brief Format SD card
 * 
 * @return ESP_OK on success, ESP_FAIL on failure
 */
esp_err_t (*sdcard_format)(void);

/**
 * @brief Get SD card mount point
 * 
 * @return Pointer to mount point string
 */
const char *(*sdcard_get_mount_point)(void);


}SDCard;

extern SDCard sdcard;

#ifdef __cplusplus
}
#endif

#endif // LIB_SDCARD_H
