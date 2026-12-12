#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "esp_timer.h"
#include "esp_log.h"
#include "esp_heap_caps.h"

#include "Global_Config.h"
#include "Image_Processing.h"
#include "AI_Engine.h"
#include "raw_image_uint8.h"

static const char *TAG = "MAIN";

#define PREPROCESS_TASK_STACK_SIZE (96 * 1024)

static QueueHandle_t xDigitQueue = NULL;

/* ======================= STRUCT ======================= */

typedef struct {
    Digit_Buffer_Struct *processed;
    int64_t preprocess_time_us;
} PreprocessedData;

static void Task_Preprocess(void *arg);
static void Task_Inference(void *arg);


extern "C" void app_main(void)
{
    if (!Init_AI_Engine())
    {
        ESP_LOGE(TAG, "AI Engine init FAILED");
        return;
    }

    // Register the PPA client / allocate its working buffers once, up front
    Image_Processing_Init();

    xDigitQueue = xQueueCreate(1, sizeof(PreprocessedData));

    // Run Preprocess and Inference with full resources
    xTaskCreatePinnedToCore(Task_Preprocess, "Preprocess", PREPROCESS_TASK_STACK_SIZE, NULL, 5, NULL, 0);
    xTaskCreatePinnedToCore(Task_Inference, "Inference", TASK_STACK_SIZE, NULL, 5, NULL, 1);

    vTaskDelete(NULL);
}

// Number of timed repetitions used to average out jitter in the benchmark below
#define BENCHMARK_RUNS 100

static void Task_Preprocess(void *arg)
{
    Digit_Buffer_Struct bench_result;

    // --- Warm-up: absorb first-call cache misses / DMA init before timing anything ---
    Process_Image_To_Digits(raw_image_uint8);
    Image_Processing_PPA_Prepare(raw_image_uint8);
    Image_Processing_PPA_Scale_Digits(&bench_result);

    // --- Benchmark: OpenCV (CPU) crop + resize, averaged over BENCHMARK_RUNS ---
    int64_t cv_total_us = 0;
    for (int n = 0; n < BENCHMARK_RUNS; n++)
    {
        int64_t t0 = esp_timer_get_time();
        bench_result = Process_Image_To_Digits(raw_image_uint8);
        cv_total_us += esp_timer_get_time() - t0;
    }
    int64_t cv_avg_us = cv_total_us / BENCHMARK_RUNS;
    ESP_LOGI(TAG, "Preprocess [OpenCV]        avg time: %.2f ms (%d runs)", cv_avg_us / 1000.0f, BENCHMARK_RUNS);

    // --- Benchmark: PPA hardware crop+scale only, averaged over BENCHMARK_RUNS ---
    // The GRAY8->RGB888 conversion is done once beforehand so it isn't counted against the
    // PPA engine itself (only the 5 ppa_do_scale_rotate_mirror transactions are timed).
    Image_Processing_PPA_Prepare(raw_image_uint8);

    int64_t ppa_total_us = 0;
    for (int n = 0; n < BENCHMARK_RUNS; n++)
    {
        int64_t t0 = esp_timer_get_time();
        Image_Processing_PPA_Scale_Digits(&bench_result);
        ppa_total_us += esp_timer_get_time() - t0;
    }
    int64_t ppa_avg_us = ppa_total_us / BENCHMARK_RUNS;
    ESP_LOGI(TAG, "Preprocess [PPA scale-only] avg time: %.2f ms (%d runs)", ppa_avg_us / 1000.0f, BENCHMARK_RUNS);

    ESP_LOGI(TAG, "PPA speedup (resize only): %.2fx", (float)cv_avg_us / (float)ppa_avg_us);

    // Feed the AI pipeline with the PPA (hardware-accelerated) result
    Digit_Buffer_Struct *processed = (Digit_Buffer_Struct *)heap_caps_malloc(sizeof(Digit_Buffer_Struct), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    if (!processed)
    {
        ESP_LOGE(TAG, "PSRAM malloc failed");
        vTaskDelete(NULL);
        return;
    }

    *processed = bench_result;

    PreprocessedData data = {
        .processed = processed,
        .preprocess_time_us = ppa_avg_us};

    xQueueSend(xDigitQueue, &data, portMAX_DELAY);

    vTaskDelete(NULL);
}

static void Task_Inference(void *arg)
{
    PreprocessedData preprocess_data = {0};

    xQueueReceive(xDigitQueue, &preprocess_data, portMAX_DELAY);

    int64_t total_inference_start = esp_timer_get_time();

    for (int i = 0; i < DIGIT_COUNT; i++)
    {
        int cls = -1;
        float prob = 0.0f;

        int64_t t0 = esp_timer_get_time();

        Run_Inference_Single_Digit( preprocess_data.processed->Split_Images[i], &cls, &prob);

        int64_t t1 = esp_timer_get_time();
        int64_t inference_time_us = (t1 - t0);

        ESP_LOGI(TAG, "Digit %d | Class=%d | Prob=%.3f | Time=%.2f ms", i, cls, prob, inference_time_us / 1000.0f);
    }

    int64_t total_inference_time_us = esp_timer_get_time() - total_inference_start;
    ESP_LOGI(TAG, "Total inference time: %.2f ms", total_inference_time_us / 1000.0f);

    heap_caps_free(preprocess_data.processed);

    vTaskDelete(NULL);
}


