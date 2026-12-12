#include <cam_init.h>

void app_main(void)
{

    camera_init();

    while (1)
    {
        camera_fb_t *fb = esp_camera_fb_get();
        if(fb == NULL) {
            ESP_LOGE("CAMERA", "Failed to capture image");
        } else {
            ESP_LOGI("CAMERA", "Image captured successfully - Size: %zu bytes", fb->len);
            esp_camera_fb_return(fb);  // Important: return the frame buffer
        }
        // Your main loop code here
        vTaskDelay(pdMS_TO_TICKS(1000)); // Delay for 1 second using proper macro
    }

}
