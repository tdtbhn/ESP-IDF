#include <lib_camera.h>
#include <lib_sdcard.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include <sys/stat.h>
#include <errno.h>
#include <dirent.h>
#include <string.h>

// Include necessary headers for camera and SD card operations
static const char *TAG = "[MAIN]";
static const char *TAG_CAMERA = "[CAMERA]";
static const char *TAG_SDCARD = "[SDCARD]";
static int image_counter = 0;

// Queue handle for image data transfer
static QueueHandle_t image_queue = NULL;

// Structure for image data in queue
typedef struct
{
    uint8_t *data;
    size_t len;
    int counter;
} image_data_t;

void task_camera(void *pvParameters);
void task_sdcard(void *pvParameters);
void init(void);

void app_main(void)
{
    init();
    // Monitor system
    while (1)
    {
        vTaskDelay(pdMS_TO_TICKS(3000)); // 30 seconds
        ESP_LOGI(TAG, "System status - Photos taken: %d", image_counter);
    }
}

void init(void)
{
    ESP_LOGI(TAG, "Starting Camera System...");

    // Initialize camera
    esp_err_t ret = camera_init();
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Camera init failed: 0x%x", ret);
        return;
    }
    ESP_LOGI(TAG, "Camera initialized successfully");

    // Initialize SD card
    ret = _SDCard.init(DEFAULT_SD_CLK, DEFAULT_SD_CMD, DEFAULT_SD_D0, 400000);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "SD card init failed: 0x%x", ret);
        return;
    }

    // Mount SD card
    ret = _SDCard.mount();
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "SD card mount failed: 0x%x", ret);
        return;
    }

    // Get SD card info
    _SDCard.get_card_info();

    // Create queue for image data transfer
    image_queue = xQueueCreate(10, sizeof(image_data_t));
    if (image_queue == NULL)
    {
        ESP_LOGE(TAG, "Failed to create image queue");
        return;
    }

    // Create tasks
    xTaskCreatePinnedToCore(task_camera, "camera_task", 8192, NULL, 5, NULL, 0);
    xTaskCreatePinnedToCore(task_sdcard, "sdcard_task", 4096, NULL, 4, NULL, 1);

    ESP_LOGI(TAG, "All tasks created successfully");
    ESP_LOGI(TAG, "System ready! Auto-capturing photos every 5 seconds...");
}

void task_camera(void *pvParameters)
{
    ESP_LOGI(TAG_CAMERA, "Task started - taking photos every 5 seconds");

    while (1)
    {
        ESP_LOGI(TAG_CAMERA, "Taking photo #%d...", image_counter);

        // Capture image
        camera_fb_t *fb = esp_camera_fb_get();
        if (fb == NULL)
        {
            ESP_LOGE(TAG_CAMERA, "Failed to capture image");
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }

        ESP_LOGI(TAG_CAMERA, "Image captured (%zu bytes)", fb->len);

        // Allocate memory for image data
        uint8_t *image_data = (uint8_t *)malloc(fb->len);
        if (image_data == NULL)
        {
            ESP_LOGE(TAG_CAMERA, "Failed to allocate memory");
            esp_camera_fb_return(fb);
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }

        // Copy image data
        memcpy(image_data, fb->buf, fb->len);

        // Create queue item
        image_data_t queue_item = {
            .data = image_data,
            .len = fb->len,
            .counter = image_counter++};

        // Send image buffer to SD card task via queue
        if (xQueueSend(image_queue, &queue_item, pdMS_TO_TICKS(1000)) != pdTRUE)
        {
            ESP_LOGW(TAG_CAMERA, "Queue full, dropping image");
            free(image_data);
        }
        else
        {
            ESP_LOGI(TAG_CAMERA, "Image sent to SD card task - capture completed");
        }

        // Return frame buffer
        esp_camera_fb_return(fb);

        // Wait 5 seconds before next photo
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

void task_sdcard(void *pvParameters)
{
    image_data_t received_image;
    ESP_LOGI(TAG_SDCARD, "Task started - waiting for images");

    while (1)
    {
        // Wait for image buffer from camera task via queue
        if (xQueueReceive(image_queue, &received_image, portMAX_DELAY) == pdTRUE)
        {
            ESP_LOGI(TAG_SDCARD, "Received image #%d - starting write", received_image.counter);

            // Create filename
            char filename[32];
            snprintf(filename, sizeof(filename), "/sdcard/img%04d.jpg", received_image.counter);

            // Open file for writing
            FILE *file = fopen(filename, "wb");
            if (file == NULL)
            {
                ESP_LOGE(TAG_SDCARD, "Failed to open file: %s", filename);
                free(received_image.data);
                continue;
            }

            // Write image data to file
            size_t written = fwrite(received_image.data, 1, received_image.len, file);
            fclose(file);

            if (written != received_image.len)
            {
                ESP_LOGE(TAG_SDCARD, "Write failed");
            }
            else
            {
                ESP_LOGI(TAG_SDCARD, "Image #%d saved (%zu bytes) - write completed", received_image.counter, written);
            }

            // Free allocated memory
            free(received_image.data);
        }
    }
}
