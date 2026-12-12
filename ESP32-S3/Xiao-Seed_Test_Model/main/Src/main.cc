#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "model_bench.h"

static void bench_task(void *) {
    model_bench_run_all();
    vTaskDelete(nullptr);
}

extern "C" void app_main(void) {
    esp_log_level_set("*", ESP_LOG_ERROR);
    // Default main task stack (3.5 KB) is too small for TFLM.
    xTaskCreate(bench_task, "bench", 8192, nullptr, 5, nullptr);
}
