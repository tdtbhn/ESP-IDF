#include "Image_Processing.h"

#ifdef EPS
#undef EPS
#endif
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <string.h>

#include "esp_cache.h"
#include "esp_private/esp_cache_private.h"
#include "esp_log.h"

#define RAW_IMAGE_WIDTH  391
#define RAW_IMAGE_HEIGHT 100

static const char *IMG_TAG = "IMG_PPA";
/**
 * @brief function to process raw image data into individual digit images
 * @details This function takes raw grayscale image data, splits it into individual digit images,
 *          resizes each digit to the required input size for the AI model, and stores them in a structured buffer.
 * @param Input_Raw_Data -> Pointer to the raw grayscale image data
 * @return Digit_Buffer_Struct  -> Struct containing processed digit images
 */
Digit_Buffer_Struct Process_Image_To_Digits(const uint8_t *Input_Raw_Data)
{
    Digit_Buffer_Struct Result_Buffer;

    // create OpenCV Mat from raw data with size 100x391(image in this project)
    cv::Mat Img_Gray(100, 391, CV_8UC1, (void *)Input_Raw_Data);

    // Calculate width of each digit based on total image width and number of digits
    int Step_Width = Img_Gray.cols / DIGIT_COUNT;

    // this loop processes each digit
    for (int i = 0; i < DIGIT_COUNT; i++)
    {
        int Start_X = i * Step_Width;
        // Handle the last digit to include any remaining pixels
        int Current_Width = (i == DIGIT_COUNT - 1) ? (Img_Gray.cols - Start_X) : Step_Width;

        // cut out the digit region from the main image
        cv::Rect Region_Of_Interest(Start_X, 0, Current_Width, Img_Gray.rows);
        cv::Mat Digit_ROI = Img_Gray(Region_Of_Interest);

        // resize the digit to the model's expected input size
        cv::Mat Resized_Digit;
        cv::resize(Digit_ROI, Resized_Digit, cv::Size(DIGIT_WIDTH, DIGIT_HEIGHT), 0, 0, cv::INTER_LINEAR);

        // copy resized digit data to the result buffer
        memcpy(Result_Buffer.Split_Images[i], Resized_Digit.data, DIGIT_WIDTH * DIGIT_HEIGHT);
    }

    return Result_Buffer;
}

/* ================= PPA (Pixel Processing Accelerator) path =================
 * PPA_SRM_COLOR_MODE_GRAY8 is only wired up in hardware from P4 ECO v3.0 onward
 * (see ppa_ll_srm_is_color_mode_supported()); this board is v1.3, so GRAY8 is rejected
 * with ESP_ERR_INVALID_ARG. RGB888 is supported on every revision, so the single gray
 * channel is replicated into R=G=B before the SRM call and one channel is read back out
 * afterwards (R==G==B is preserved through scaling since all 3 channels are identical).
 */

static ppa_client_handle_t s_Ppa_Srm_Handle = NULL;
static uint8_t *s_Rgb_In_Buf = NULL;   // RAW_IMAGE_WIDTH x RAW_IMAGE_HEIGHT, RGB888
static uint8_t *s_Ppa_Out_Buf = NULL;  // DIGIT_WIDTH x DIGIT_HEIGHT, RGB888, reused per digit
static size_t s_Ppa_Out_Buf_Size = 0;  // cache-line aligned size of s_Ppa_Out_Buf
static bool s_Ppa_Initialized = false;

/**
 * @brief Registers the PPA SRM client and allocates the working buffers once, instead of
 *        paying ppa_register_client/heap_caps_malloc cost on every preprocessing call.
 */
void Image_Processing_Init(void)
{
    ppa_client_config_t Ppa_Srm_Config = {
        .oper_type = PPA_OPERATION_SRM,
        .max_pending_trans_num = 1,
    };

    esp_err_t Err = ppa_register_client(&Ppa_Srm_Config, &s_Ppa_Srm_Handle);
    if (Err != ESP_OK)
    {
        ESP_LOGE(IMG_TAG, "ppa_register_client failed: %s", esp_err_to_name(Err));
        return;
    }

    // GRAY8->RGB888 staging buffer for the whole source image; PSRAM since it's ~117KB
    size_t Raw_Pixel_Count = (size_t)RAW_IMAGE_WIDTH * RAW_IMAGE_HEIGHT;
    s_Rgb_In_Buf = (uint8_t *)heap_caps_malloc(Raw_Pixel_Count * 3, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    // PPA output buffer address & size must be aligned to the cache line size the driver
    // enforces (computed from SPIRAM|DMA caps internally, regardless of where it actually lives)
    size_t Alignment = 0;
    esp_cache_get_alignment(MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA, &Alignment);

    size_t Digit_Rgb_Buf_Size = DIGIT_WIDTH * DIGIT_HEIGHT * 3;
    s_Ppa_Out_Buf_Size = (Digit_Rgb_Buf_Size + Alignment - 1) & ~(Alignment - 1);

    // Small (few KB) and read back every transaction, so keep it in fast internal RAM
    s_Ppa_Out_Buf = (uint8_t *)heap_caps_aligned_alloc(Alignment, s_Ppa_Out_Buf_Size,
                                                       MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);

    if (!s_Rgb_In_Buf || !s_Ppa_Out_Buf)
    {
        ESP_LOGE(IMG_TAG, "Image_Processing_Init: buffer allocation failed");
        return;
    }

    s_Ppa_Initialized = true;
}

void Image_Processing_Deinit(void)
{
    if (!s_Ppa_Initialized)
    {
        return;
    }

    heap_caps_free(s_Ppa_Out_Buf);
    heap_caps_free(s_Rgb_In_Buf);
    ppa_unregister_client(s_Ppa_Srm_Handle);

    s_Ppa_Out_Buf = NULL;
    s_Rgb_In_Buf = NULL;
    s_Ppa_Srm_Handle = NULL;
    s_Ppa_Initialized = false;
}

/**
 * @brief Expands the raw GRAY8 image into the persistent RGB888 staging buffer.
 *        Split out from Image_Processing_PPA_Scale_Digits so a benchmark can convert once
 *        and time just the PPA hardware transactions afterwards.
 */
void Image_Processing_PPA_Prepare(const uint8_t *Input_Raw_Data)
{
    if (!s_Ppa_Initialized)
    {
        ESP_LOGE(IMG_TAG, "Image_Processing_Init() must be called first");
        return;
    }

    size_t Raw_Pixel_Count = (size_t)RAW_IMAGE_WIDTH * RAW_IMAGE_HEIGHT;
    for (size_t p = 0; p < Raw_Pixel_Count; p++)
    {
        uint8_t Gray_Val = Input_Raw_Data[p];
        s_Rgb_In_Buf[p * 3 + 0] = Gray_Val;
        s_Rgb_In_Buf[p * 3 + 1] = Gray_Val;
        s_Rgb_In_Buf[p * 3 + 2] = Gray_Val;
    }
}

/**
 * @brief Runs the 5 PPA hardware crop+scale transactions against whatever is currently in the
 *        RGB888 staging buffer (see Image_Processing_PPA_Prepare) and collapses each result
 *        back down to GRAY8.
 */
void Image_Processing_PPA_Scale_Digits(Digit_Buffer_Struct *Result_Buffer)
{
    if (!s_Ppa_Initialized)
    {
        ESP_LOGE(IMG_TAG, "Image_Processing_Init() must be called first");
        return;
    }

    int Step_Width = RAW_IMAGE_WIDTH / DIGIT_COUNT;

    // Declared once outside the loop; only the per-digit crop fields are mutated below
    ppa_srm_oper_config_t Srm_Config = {
        .in = {
            .buffer = s_Rgb_In_Buf,
            .pic_w = RAW_IMAGE_WIDTH,
            .pic_h = RAW_IMAGE_HEIGHT,
            .block_h = RAW_IMAGE_HEIGHT,
            .block_offset_y = 0,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB888,
        },
        .out = {
            .buffer = s_Ppa_Out_Buf,
            .buffer_size = s_Ppa_Out_Buf_Size,
            .pic_w = DIGIT_WIDTH,
            .pic_h = DIGIT_HEIGHT,
            .block_offset_x = 0,
            .block_offset_y = 0,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB888,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
        .scale_y = (float)DIGIT_HEIGHT / (float)RAW_IMAGE_HEIGHT,
        .mirror_x = false,
        .mirror_y = false,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };

    for (int i = 0; i < DIGIT_COUNT; i++)
    {
        int Start_X = i * Step_Width;
        int Current_Width = (i == DIGIT_COUNT - 1) ? (RAW_IMAGE_WIDTH - Start_X) : Step_Width;

        Srm_Config.in.block_offset_x = (uint32_t)Start_X;
        Srm_Config.in.block_w = (uint32_t)Current_Width;
        Srm_Config.scale_x = (float)DIGIT_WIDTH / (float)Current_Width;

        esp_err_t Err = ppa_do_scale_rotate_mirror(s_Ppa_Srm_Handle, &Srm_Config);
        if (Err != ESP_OK)
        {
            ESP_LOGE(IMG_TAG, "PPA SRM failed on digit %d: %s", i, esp_err_to_name(Err));
            continue;
        }

        // Collapse RGB888 (R=G=B) back down to a single GRAY8 channel
        uint8_t *Digit_Out = Result_Buffer->Split_Images[i];
        for (int p = 0; p < DIGIT_WIDTH * DIGIT_HEIGHT; p++)
        {
            Digit_Out[p] = s_Ppa_Out_Buf[p * 3];
        }
    }
}

/**
 * @brief Hardware-accelerated version of Process_Image_To_Digits using the ESP32-P4 PPA
 *        (Pixel Processing Accelerator) SRM (Scale-Rotate-Mirror) engine instead of OpenCV.
 * @param Input_Raw_Data -> Pointer to the raw grayscale image data (391x100, GRAY8)
 * @return Digit_Buffer_Struct -> Struct containing processed digit images
 */
Digit_Buffer_Struct Process_Image_To_Digits_PPA(const uint8_t *Input_Raw_Data)
{
    Digit_Buffer_Struct Result_Buffer = {0};

    Image_Processing_PPA_Prepare(Input_Raw_Data);
    Image_Processing_PPA_Scale_Digits(&Result_Buffer);

    return Result_Buffer;
}
