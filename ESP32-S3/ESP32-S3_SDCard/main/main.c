#include <string.h>
#include <sys/unistd.h>
#include <sys/stat.h>
#include "esp_log.h"
#include "lib_sdcard.h"

static const char *TAG = "example";

#define EXAMPLE_MAX_CHAR_SIZE    64

void app_main(void)
{
    esp_err_t ret;
    char data[EXAMPLE_MAX_CHAR_SIZE];
    
    ESP_LOGI(TAG, "Starting SD Card example using library");
    
    // Initialize SD card using the library
    ret = _SDCard.init(DEFAULT_SD_CLK, DEFAULT_SD_CMD, DEFAULT_SD_D0, 400000);
    if (ret != ESP_OK) 
    {
        ESP_LOGE(TAG, "Failed to initialize SD card");
        return;
    }
    
    // Mount SD card
    ret = _SDCard.mount();
    if (ret != ESP_OK) 
    {
        ESP_LOGE(TAG, "Failed to mount SD card");
        return;
    }
    
    // Check if card is mounted
    if (_SDCard.is_mounted()) 
    {
        ESP_LOGI(TAG, "SD card is mounted successfully");
        
        // Get and print card information
        _SDCard.get_card_info();
        
        // Write a test file
        const char *file_hello = SD_MOUNT_POINT"/hello.txt";
        snprintf(data, EXAMPLE_MAX_CHAR_SIZE, "Hello from ESP32-S3!\n");
        
        ret = _SDCard.write(file_hello, data);
        if (ret != ESP_OK) 
        {
            ESP_LOGE(TAG, "Failed to write file");
            goto cleanup;
        }
        
        // Read the file back
        memset(data, 0, EXAMPLE_MAX_CHAR_SIZE);
        ret = _SDCard.read(file_hello, data, EXAMPLE_MAX_CHAR_SIZE);
        if (ret != ESP_OK) 
        {
            ESP_LOGE(TAG, "Failed to read file");
            goto cleanup;
        }
        
        // Rename file
        const char *file_foo = SD_MOUNT_POINT"/foo.txt";
        struct stat st;
        if (stat(file_foo, &st) == 0) 
        
        {
            unlink(file_foo);
        }
        
        ESP_LOGI(TAG, "Renaming file %s to %s", file_hello, file_foo);
        if (rename(file_hello, file_foo) != 0) 
        {
            ESP_LOGE(TAG, "Rename failed");
            goto cleanup;
        }
        
        // Read the renamed file
        memset(data, 0, EXAMPLE_MAX_CHAR_SIZE);
        ret = _SDCard.read(file_foo, data, EXAMPLE_MAX_CHAR_SIZE);
        if (ret != ESP_OK) 
        {
            ESP_LOGE(TAG, "Failed to read renamed file");
            goto cleanup;
        }
        
        // Create another test file
        const char *file_nihao = SD_MOUNT_POINT"/nihao.txt";
        snprintf(data, EXAMPLE_MAX_CHAR_SIZE, "Nihao from ESP32-S3 Library!\n");
        
        ret = _SDCard.write(file_nihao, data);
        if (ret != ESP_OK) 
        {
            ESP_LOGE(TAG, "Failed to write second file");
            goto cleanup;
        }
        
        // Read the second file
        memset(data, 0, EXAMPLE_MAX_CHAR_SIZE);
        ret = _SDCard.read(file_nihao, data, EXAMPLE_MAX_CHAR_SIZE);
        if (ret != ESP_OK) 
        {
            ESP_LOGE(TAG, "Failed to read second file");
            goto cleanup;
        }
        
    } 
    else 
    {
        ESP_LOGE(TAG, "SD card is not mounted");
    }
    
cleanup:
    // Unmount the SD card
    ret = _SDCard.unmount();
    if (ret == ESP_OK) 
    {
        ESP_LOGI(TAG, "SD card unmounted successfully");
    } 
    else 
    {
        ESP_LOGE(TAG, "Failed to unmount SD card");
    }
    
    ESP_LOGI(TAG, "Example finished");
}
