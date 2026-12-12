# Camera Initialization Component

## Description
This component provides camera initialization and configuration functionality for ESP32-S3. It is designed to work with OV2640/OV5640 camera modules through DVPI interface.

## Features
- Camera initialization with optimal configuration
- Automatic PSRAM detection and resolution adjustment
- Image parameter configuration (brightness, contrast, saturation)
- Retry mechanism when initialization fails
- JPEG format support with frame buffer in PSRAM
- Image quality optimization with filters

## GPIO Configuration

### Camera Pins (ESP32-S3)
```
PWDN_GPIO_NUM    : -1 (not used)
RESET_GPIO_NUM   : -1 (not used) 
XCLK_GPIO_NUM    : 15
SIOD_GPIO_NUM    : 4  (SDA)
SIOC_GPIO_NUM    : 5  (SCL)
Y2_GPIO_NUM      : 11 (D0)
Y3_GPIO_NUM      : 9  (D1)
Y4_GPIO_NUM      : 8  (D2)
Y5_GPIO_NUM      : 10 (D3)
Y6_GPIO_NUM      : 12 (D4)
Y7_GPIO_NUM      : 18 (D5)
Y8_GPIO_NUM      : 17 (D6)
Y9_GPIO_NUM      : 16 (D7)
VSYNC_GPIO_NUM   : 6
HREF_GPIO_NUM    : 7
PCLK_GPIO_NUM    : 13
```

## Usage

### 1. Add component to CMakeLists.txt
```cmake
idf_component_register(SRCS "main.c"
                    INCLUDE_DIRS "."
                    REQUIRES "esp32-camera" "lib_camera"
                    )
```

### 2. Include header file
```c
#include "cam_init.h"
```

### 3. Initialize camera
```c
void app_main(void)
{
    esp_err_t ret = camera_init();
    if (ret != ESP_OK) {
        ESP_LOGE("APP", "Camera initialization failed");
        return;
    }
    
    ESP_LOGI("APP", "Camera ready!");
    
    // Use camera...
}
```

### 4. Capture image
```c
camera_fb_t *fb = esp_camera_fb_get();
if (fb) {
    // Process image data
    printf("Picture taken! Size: %zu bytes\n", fb->len);
    
    // Return frame buffer
    esp_camera_fb_return(fb);
}
```

## Camera Configuration

### With PSRAM (Recommended)
- **Resolution**: UXGA (1600x1200)
- **JPEG Quality**: 9 (high quality)
- **Frame Buffer**: Stored in PSRAM
- **Frame Count**: 2 buffers

### Without PSRAM
- **Resolution**: 96x96 (low)
- **JPEG Quality**: 12 (lower quality)
- **Frame Buffer**: Stored in DRAM
- **Frame Count**: 2 buffers

## Image Optimization
Component automatically applies optimal settings:
- **Denoise**: Noise reduction
- **Mirror/Flip**: Horizontal and vertical flip
- **Brightness**: Increase brightness (+1)
- **Contrast**: Increase contrast (+1)
- **Saturation**: Increase color saturation (+1)
- **White Balance**: Automatic white balance
- **Auto Exposure**: Automatic exposure control
- **Auto Gain**: Automatic gain control
- **Sharpness**: Image sharpening (+2)

## Error Handling
- Retry 3 times if initialization fails
- 500ms delay between attempts
- Detailed error logging for debugging

## Requirements
- ESP-IDF v5.0+
- ESP32-S3 with PSRAM (recommended)
- Compatible camera module (OV2640/OV5640)
- esp32-camera component

## Dependencies
```cmake
REQUIRES esp32-camera
```

## Complete Example
See `main/main.c` file for integration with SD Card and other components.

## Troubleshooting

### Camera init failed
- Check GPIO connections
- Ensure camera module is properly powered
- Verify camera module compatibility

### Low resolution warning
- ESP32-S3 does not have PSRAM
- Upgrade to ESP32-S3 with PSRAM for high resolution

### Memory issues
- Increase heap size in menuconfig
- Use PSRAM for frame buffer
- Reduce frame buffer count if necessary

## License
Licensed under the same license as ESP32-Camera component.