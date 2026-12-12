/*
 * Capture path: OV5647 -> MIPI-CSI -> ISP -> RGB565 in PSRAM -> hardware JPEG.
 *
 * The ISP hands us raw pixels through V4L2 (/dev/video0). The P4's JPEG
 * peripheral then compresses each frame in place, so the HTTP layer only ever
 * touches a ready-made JPEG.
 */

#include "camera.h"

#include <string.h>
#include <inttypes.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "driver/jpeg_encode.h"

#include "linux/videodev2.h"
#include "esp_video_init.h"
#include "esp_video_device.h"

#include "cam_pins.h"

#define CAM_BUF_COUNT       2

static const char *TAG = "camera";

static int s_fd = -1;
static void *s_buf[CAM_BUF_COUNT];
static size_t s_buf_len[CAM_BUF_COUNT];
static uint32_t s_width;
static uint32_t s_height;

static jpeg_encoder_handle_t s_jpeg;
static jpeg_enc_input_format_t s_src_type;
static jpeg_down_sampling_type_t s_sub_sample;
static uint8_t *s_jpeg_buf;
static size_t s_jpeg_buf_size;
static SemaphoreHandle_t s_lock;

static void fourcc_str(uint32_t fmt, char out[5])
{
    out[0] = fmt & 0xFF;
    out[1] = (fmt >> 8) & 0xFF;
    out[2] = (fmt >> 16) & 0xFF;
    out[3] = (fmt >> 24) & 0xFF;
    out[4] = '\0';
}

/* The JPEG peripheral only accepts a handful of input layouts; map the V4L2
 * fourcc onto one of them. */
static esp_err_t map_jpeg_input(uint32_t v4l2_fmt)
{
    switch (v4l2_fmt) {
    case V4L2_PIX_FMT_RGB565:
        s_src_type = JPEG_ENCODE_IN_FORMAT_RGB565;
        s_sub_sample = JPEG_DOWN_SAMPLING_YUV422;
        return ESP_OK;
    case V4L2_PIX_FMT_RGB24:
        s_src_type = JPEG_ENCODE_IN_FORMAT_RGB888;
        s_sub_sample = JPEG_DOWN_SAMPLING_YUV444;
        return ESP_OK;
    case V4L2_PIX_FMT_YUV422P:
        s_src_type = JPEG_ENCODE_IN_FORMAT_YUV422;
        s_sub_sample = JPEG_DOWN_SAMPLING_YUV422;
        return ESP_OK;
    case V4L2_PIX_FMT_GREY:
        s_src_type = JPEG_ENCODE_IN_FORMAT_GRAY;
        s_sub_sample = JPEG_DOWN_SAMPLING_GRAY;
        return ESP_OK;
    default:
        return ESP_ERR_NOT_SUPPORTED;
    }
}

/* Bring up CSI + ISP. The sensor driver is auto-detected over SCCB. */
static esp_err_t video_init(i2c_master_bus_handle_t sccb_bus)
{
    /* Reuse the bus cam_check opened instead of letting esp_video create one. */
    esp_video_init_csi_config_t csi_cfg = {
        .sccb_config = {
            .init_sccb = false,
            .i2c_handle = sccb_bus,
            .freq = CAM_SCCB_FREQ_HZ,
        },
        .reset_pin = CAM_RESET_PIN,
        .pwdn_pin = CAM_PWDN_PIN,
    };
    esp_video_init_config_t cfg = {
        .csi = &csi_cfg,
    };

    esp_err_t ret = esp_video_init_with_flags(&cfg,
                        ESP_VIDEO_INIT_FLAGS_MIPI_CSI | ESP_VIDEO_INIT_FLAGS_ISP);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_video_init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "video pipeline up, %s created", ESP_VIDEO_MIPI_CSI_DEVICE_NAME);
    return ESP_OK;
}

/* Pick an output format the JPEG encoder can eat, preferring RGB565. */
static esp_err_t select_format(void)
{
    ESP_LOGI(TAG, "formats offered by the ISP:");
    struct v4l2_fmtdesc fmtdesc = { .index = 0, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE };
    while (ioctl(s_fd, VIDIOC_ENUM_FMT, &fmtdesc) == 0) {
        char cc[5];
        fourcc_str(fmtdesc.pixelformat, cc);
        ESP_LOGI(TAG, "  [%u] %s (%s)", fmtdesc.index, cc, fmtdesc.description);
        fmtdesc.index++;
    }

    struct v4l2_format fmt = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE };
    if (ioctl(s_fd, VIDIOC_G_FMT, &fmt) != 0) {
        ESP_LOGE(TAG, "G_FMT failed: errno %d", errno);
        return ESP_FAIL;
    }

    static const uint32_t preferred[] = {
        V4L2_PIX_FMT_RGB565,
        V4L2_PIX_FMT_YUV422P,
        V4L2_PIX_FMT_RGB24,
    };
    for (int i = 0; i < (int)(sizeof(preferred) / sizeof(preferred[0])); i++) {
        fmt.fmt.pix.pixelformat = preferred[i];
        if (ioctl(s_fd, VIDIOC_S_FMT, &fmt) == 0 && map_jpeg_input(preferred[i]) == ESP_OK) {
            break;
        }
        if (i == (int)(sizeof(preferred) / sizeof(preferred[0])) - 1) {
            ESP_LOGE(TAG, "no ISP output format is usable as JPEG input");
            return ESP_ERR_NOT_SUPPORTED;
        }
    }

    if (ioctl(s_fd, VIDIOC_G_FMT, &fmt) != 0) {
        ESP_LOGE(TAG, "G_FMT failed: errno %d", errno);
        return ESP_FAIL;
    }

    s_width = fmt.fmt.pix.width;
    s_height = fmt.fmt.pix.height;

    char cc[5];
    fourcc_str(fmt.fmt.pix.pixelformat, cc);
    ESP_LOGI(TAG, "capturing %" PRIu32 "x%" PRIu32 " %s, %" PRIu32 " bytes/frame",
             s_width, s_height, cc, fmt.fmt.pix.sizeimage);
    return ESP_OK;
}

/* Request the driver's buffers, map them into our address space, queue them. */
static esp_err_t setup_buffers(void)
{
    struct v4l2_requestbuffers req = {
        .count = CAM_BUF_COUNT,
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .memory = V4L2_MEMORY_MMAP,
    };
    if (ioctl(s_fd, VIDIOC_REQBUFS, &req) != 0) {
        ESP_LOGE(TAG, "REQBUFS failed: errno %d (not enough PSRAM?)", errno);
        return ESP_FAIL;
    }

    for (int i = 0; i < CAM_BUF_COUNT; i++) {
        struct v4l2_buffer buf = {
            .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
            .memory = V4L2_MEMORY_MMAP,
            .index = i,
        };
        if (ioctl(s_fd, VIDIOC_QUERYBUF, &buf) != 0) {
            ESP_LOGE(TAG, "QUERYBUF %d failed: errno %d", i, errno);
            return ESP_FAIL;
        }
        s_buf[i] = mmap(NULL, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, s_fd, buf.m.offset);
        s_buf_len[i] = buf.length;
        if (s_buf[i] == MAP_FAILED) {
            s_buf[i] = NULL;
            ESP_LOGE(TAG, "mmap %d failed", i);
            return ESP_ERR_NO_MEM;
        }
        if (ioctl(s_fd, VIDIOC_QBUF, &buf) != 0) {
            ESP_LOGE(TAG, "QBUF %d failed: errno %d", i, errno);
            return ESP_FAIL;
        }
    }

    return ESP_OK;
}

static esp_err_t setup_jpeg(void)
{
    jpeg_encode_engine_cfg_t eng_cfg = {
        .intr_priority = 0,
        .timeout_ms = 100,
    };
    esp_err_t ret = jpeg_new_encoder_engine(&eng_cfg, &s_jpeg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "jpeg_new_encoder_engine failed: %s", esp_err_to_name(ret));
        return ret;
    }

    /* Half the raw frame is far more than a quality-70 JPEG ever needs, and the
     * helper gives us the DMA alignment the peripheral requires. */
    jpeg_encode_memory_alloc_cfg_t mem_cfg = {
        .buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER,
    };
    size_t want = s_width * s_height;
    s_jpeg_buf = jpeg_alloc_encoder_mem(want, &mem_cfg, &s_jpeg_buf_size);
    if (!s_jpeg_buf) {
        ESP_LOGE(TAG, "no memory for the %zu byte JPEG buffer", want);
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "JPEG encoder ready, quality %d, %zu byte output buffer",
             CONFIG_CAM_JPEG_QUALITY, s_jpeg_buf_size);
    return ESP_OK;
}

esp_err_t camera_init(i2c_master_bus_handle_t sccb_bus)
{
    esp_err_t ret = video_init(sccb_bus);
    if (ret != ESP_OK) {
        return ret;
    }

    s_fd = open(ESP_VIDEO_MIPI_CSI_DEVICE_NAME, O_RDWR);
    if (s_fd < 0) {
        ESP_LOGE(TAG, "open %s failed: errno %d", ESP_VIDEO_MIPI_CSI_DEVICE_NAME, errno);
        return ESP_FAIL;
    }

    struct v4l2_capability cap;
    if (ioctl(s_fd, VIDIOC_QUERYCAP, &cap) == 0) {
        ESP_LOGI(TAG, "driver='%s' card='%s'", cap.driver, cap.card);
    }

    ret = select_format();
    if (ret != ESP_OK) {
        return ret;
    }
    ret = setup_buffers();
    if (ret != ESP_OK) {
        return ret;
    }
    ret = setup_jpeg();
    if (ret != ESP_OK) {
        return ret;
    }

    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        return ESP_ERR_NO_MEM;
    }

    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(s_fd, VIDIOC_STREAMON, &type) != 0) {
        ESP_LOGE(TAG, "STREAMON failed: errno %d", errno);
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "streaming");
    return ESP_OK;
}

esp_err_t camera_get_frame(uint8_t **jpeg, size_t *jpeg_len)
{
    if (s_fd < 0) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);

    struct v4l2_buffer buf = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .memory = V4L2_MEMORY_MMAP,
    };
    if (ioctl(s_fd, VIDIOC_DQBUF, &buf) != 0) {
        ESP_LOGE(TAG, "DQBUF failed: errno %d - no data on the CSI lanes", errno);
        xSemaphoreGive(s_lock);
        return ESP_FAIL;
    }

    jpeg_encode_cfg_t enc_cfg = {
        .width = s_width,
        .height = s_height,
        .src_type = s_src_type,
        .sub_sample = s_sub_sample,
        .image_quality = CONFIG_CAM_JPEG_QUALITY,
    };
    uint32_t out_size = 0;
    esp_err_t ret = jpeg_encoder_process(s_jpeg, &enc_cfg, s_buf[buf.index], buf.bytesused,
                                         s_jpeg_buf, s_jpeg_buf_size, &out_size);

    /* The raw buffer is free the moment the encoder is done with it. */
    if (ioctl(s_fd, VIDIOC_QBUF, &buf) != 0) {
        ESP_LOGE(TAG, "QBUF failed: errno %d", errno);
        ret = ESP_FAIL;
    }

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "JPEG encode failed: %s", esp_err_to_name(ret));
        xSemaphoreGive(s_lock);
        return ret;
    }

    *jpeg = s_jpeg_buf;
    *jpeg_len = out_size;
    return ESP_OK;   /* lock stays held until camera_release_frame() */
}

void camera_release_frame(void)
{
    xSemaphoreGive(s_lock);
}

void camera_get_size(uint32_t *width, uint32_t *height)
{
    if (width) {
        *width = s_width;
    }
    if (height) {
        *height = s_height;
    }
}
