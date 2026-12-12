
/* Include ----------------------------------------------------------------- */
#include <stdio.h>
#include <stdarg.h>

#include "edge-impulse-sdk/classifier/ei_run_classifier.h"
#include "edge-impulse-sdk/dsp/image/image.hpp"

#include "driver/gpio.h"
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "lib_camera.h"

#define EI_CAMERA_RAW_FRAME_BUFFER_COLS 128
#define EI_CAMERA_RAW_FRAME_BUFFER_ROWS 128
#define EI_CAMERA_FRAME_BYTE_SIZE 3

static const char *TAG_MAIN = "MAIN";
static const char *TAG_INIT = "INIT";
static bool debug_nn = false;

uint8_t *snapshot_buf;

int camera_get_data(size_t offset, size_t length, float *out_ptr);
bool camera_capture(uint32_t img_width, uint32_t img_height, uint8_t *out_buf);

extern "C" void app_main()
{
    // gpio_pad_select_gpio(LED_PIN);
    esp_err_t err = camera_init();
    if (err != ESP_OK)
    {

        // ei_printf("Camera init failed with error 0x%x", err);
        ESP_LOGE(TAG_INIT, "Camera init failed with error 0x%x", err);
        return;
    }
    snapshot_buf = (uint8_t *)heap_caps_aligned_alloc(
        16,
        240 * 240 * 3,
        MALLOC_CAP_SPIRAM);

    while (1)
    {
        ei::signal_t signal;
        signal.total_length = EI_CAMERA_RAW_FRAME_BUFFER_COLS * EI_CAMERA_RAW_FRAME_BUFFER_ROWS * 3;
        signal.get_data = &camera_get_data;

        ei_impulse_result_t result = {0};
        EI_IMPULSE_ERROR err = run_classifier(&signal, &result, debug_nn);
        if (err != EI_IMPULSE_OK)
        {
            // ei_printf("ERR: Failed to run classifier (%d)\n", err);
            ESP_LOGE(TAG_MAIN, "ERR: Failed to run classifier (%d)", err);
            continue;
        }
        for (int i = 0; i < EI_CLASSIFIER_LABEL_COUNT; i++)
        {
            printf("Label %d: %s: %.5f\n", i, result.classification[i].label, result.classification[i].value);
        }
        vTaskDelay(2000 / portTICK_PERIOD_MS);
    }
}

#define SWAP_BGR 0 // đổi thành 0 nếu muốn thử layout RGB gốc

int camera_get_data(size_t offset, size_t length, float *out_ptr)
{
    size_t pixel_ix = offset * 3;
    size_t pixels_left = length;
    size_t out_ptr_ix = 0;

    while (pixels_left != 0)
    {
#if SWAP_BGR
        // Nếu buffer thực chất là BGR thì phải đảo lại
        uint8_t b = snapshot_buf[pixel_ix + 0];
        uint8_t g = snapshot_buf[pixel_ix + 1];
        uint8_t r = snapshot_buf[pixel_ix + 2];
#else
        // Nếu buffer đã là RGB thì giữ nguyên
        uint8_t r = snapshot_buf[pixel_ix + 0];
        uint8_t g = snapshot_buf[pixel_ix + 1];
        uint8_t b = snapshot_buf[pixel_ix + 2];
#endif

        unsigned long pixel = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
        out_ptr[out_ptr_ix] = static_cast<float>(pixel);

        out_ptr_ix++;
        pixel_ix += 3;
        pixels_left--;
    }

    return 0;
}

bool camera_capture(uint32_t img_width, uint32_t img_height, uint8_t *out_buf)
{
    bool do_resize = false;
    camera_fb_t *fb = esp_camera_fb_get();

    if (!fb)
    {
        // ei_printf("Camera capture failed\n");
        ESP_LOGE(TAG_MAIN, "Camera capture failed");
        return false;
    }

    bool converted = fmt2rgb888(fb->buf, fb->len, PIXFORMAT_JPEG, snapshot_buf);

    esp_camera_fb_return(fb);

    if (!converted)
    {
        // ei_printf("Conversion failed\n");
        ESP_LOGE(TAG_MAIN, "Conversion failed");
        return false;
    }

    if ((img_width != 128) || (img_height != 128))
    {
        do_resize = true;
    }

    if (do_resize)
    {

        ei::image::processing::crop_and_interpolate_rgb888(
            out_buf,
            240,
            240,
            out_buf,
            img_width,
            img_height);
    }

    return true;
}
