# SD Card Library for ESP32-S3 (lib_sdcard)

This library provides a simple interface for working with SD cards on ESP32-S3 using the SDMMC protocol.

## Overview

The `lib_sdcard` library provides basic functionality to:
- Initialize and configure SD cards
- Mount/Unmount filesystem
- Read and write files
- Check mount status
- Get SD card information

## Hardware Configuration

### Default pin connections for ESP32-S3:
- **CLK (Clock)**: GPIO 39
- **CMD (Command)**: GPIO 38  
- **D0 (Data)**: GPIO 40

### Default SPI speed:
- **40 MHz** (40,000,000 Hz)

## Usage

### 1. Include header file

```c
#include "lib_sdcard.h"
```

### 2. Initialize SD card

```c
// Use default configuration
esp_err_t ret = _SDCard.init(DEFAULT_SD_CLK, DEFAULT_SD_CMD, DEFAULT_SD_D0, DEFAULT_SD_SPEED_SPI);

// Or customize GPIO pins and speed
esp_err_t ret = _SDCard.init(39, 38, 40, 400000); // 400kHz speed for initialization
```

### 3. Mount filesystem

```c
esp_err_t ret = _SDCard.mount();
if (ret == ESP_OK) {
    ESP_LOGI("APP", "SD card mounted successfully");
}
```

### 4. Check mount status

```c
if (_SDCard.is_mounted()) {
    ESP_LOGI("APP", "SD card is ready to use");
}
```

### 5. Get SD card information

```c
esp_err_t ret = _SDCard.get_card_info();
```

### 6. Write file

```c
const char *filename = "/sdcard/test.txt";
const char *data = "Hello ESP32-S3!";

esp_err_t ret = _SDCard.write(filename, data);
if (ret == ESP_OK) {
    ESP_LOGI("APP", "File written successfully");
}
```

### 7. Read file

```c
const char *filename = "/sdcard/test.txt";
char buffer[64];

esp_err_t ret = _SDCard.read(filename, buffer, sizeof(buffer));
if (ret == ESP_OK) {
    ESP_LOGI("APP", "File content: %s", buffer);
}
```

### 8. Unmount when finished

```c
esp_err_t ret = _SDCard.unmount();
if (ret == ESP_OK) {
    ESP_LOGI("APP", "SD card unmounted successfully");
}
```

## Complete Example

```c
#include "lib_sdcard.h"

void app_main(void)
{
    esp_err_t ret;
    char buffer[64];
    
    // 1. Initialize SD card
    ret = _SDCard.init(DEFAULT_SD_CLK, DEFAULT_SD_CMD, DEFAULT_SD_D0, 400000);
    if (ret != ESP_OK) {
        ESP_LOGE("APP", "Failed to initialize SD card");
        return;
    }
    
    // 2. Mount filesystem
    ret = _SDCard.mount();
    if (ret != ESP_OK) {
        ESP_LOGE("APP", "Failed to mount SD card");
        return;
    }
    
    // 3. Check status
    if (_SDCard.is_mounted()) {
        ESP_LOGI("APP", "SD card mounted successfully");
        
        // 4. Get card information
        _SDCard.get_card_info();
        
        // 5. Write file
        const char *filename = "/sdcard/hello.txt";
        const char *data = "Hello from ESP32-S3!";
        
        ret = _SDCard.write(filename, data);
        if (ret == ESP_OK) {
            ESP_LOGI("APP", "File written successfully");
            
            // 6. Read file
            ret = _SDCard.read(filename, buffer, sizeof(buffer));
            if (ret == ESP_OK) {
                ESP_LOGI("APP", "File content: %s", buffer);
            }
        }
    }
    
    // 7. Unmount when finished
    _SDCard.unmount();
}
```

## API Reference

### SDCard Struct

The library uses a `SDCard` struct with function pointers:

```c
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

extern SDCard _SDCard; // Ready-to-use instance
```

### Main Functions

#### `init(clk, cmd, d0, speed_spi)`
- **Description**: Initialize hardware configuration for SD card
- **Parameters**:
  - `clk`: GPIO for clock signal
  - `cmd`: GPIO for command signal
  - `d0`: GPIO for data signal
  - `speed_spi`: SPI speed (Hz)
- **Returns**: `ESP_OK` if successful

#### `mount()`
- **Description**: Mount filesystem and make it ready for use
- **Returns**: `ESP_OK` if successful

#### `unmount()`
- **Description**: Unmount filesystem and release resources
- **Returns**: `ESP_OK` if successful

#### `read(path, buffer, buffer_size)`
- **Description**: Read file contents
- **Parameters**:
  - `path`: File path (e.g., "/sdcard/test.txt")
  - `buffer`: Buffer to store read data
  - `buffer_size`: Buffer size
- **Returns**: `ESP_OK` if successful

#### `write(path, data)`
- **Description**: Write data to file
- **Parameters**:
  - `path`: File path
  - `data`: Data to write
- **Returns**: `ESP_OK` if successful

#### `is_mounted()`
- **Description**: Check mount status
- **Returns**: `true` if mounted, `false` otherwise

#### `get_card_info()`
- **Description**: Print detailed SD card information
- **Returns**: `ESP_OK` if successful

## Defined Constants

```c
#define DEFAULT_SD_CLK           39
#define DEFAULT_SD_CMD           38
#define DEFAULT_SD_D0            40
#define DEFAULT_SD_SPEED_SPI     40000000
#define DEFAULT_MAX_CHAR_SIZE    64
#define SD_MOUNT_POINT           "/sdcard"
```

## Error Handling

The library returns standard ESP-IDF error codes:
- `ESP_OK`: Success
- `ESP_FAIL`: General error
- `ESP_ERR_INVALID_STATE`: Card not mounted
- Other error codes from ESP-IDF

## Important Notes

1. **Always call `init()` before `mount()`**
2. **Check mount status before reading/writing**
3. **Call `unmount()` when finished to release resources**
4. **Use full paths starting with `/sdcard/`**
5. **Initialization speed should be low (400kHz) for compatibility**

## Troubleshooting

### Mount failure
- Check hardware connections
- Ensure SD card is properly formatted (FAT32)
- Try reducing SPI speed to 400kHz

### Read/write file errors
- Check if card is mounted
- Ensure file path format is correct
- Check SD card access permissions

### Initialization errors
- Check GPIO configuration
- Ensure SD card is properly inserted
- Check SD card power supply