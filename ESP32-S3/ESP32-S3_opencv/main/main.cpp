#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include "esp_log.h"
#include "esp_system.h"
#include "esp_spiffs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "image.h"
#include "canny.h"
#include "esp_timer.h"

static const char *TAG = "OpenCV_Test";

std::vector<uint8_t> canny_edges(const std::vector<uint8_t> &image_data, int W, int H,
                                 double threshold1 = 50, double threshold2 = 150)
{
    cv::Mat img(H, W, CV_8UC1, (void *)image_data.data());
    cv::Mat edges;
    cv::Canny(img, edges, threshold1, threshold2);
    std::vector<uint8_t> edge_vec(edges.begin<uint8_t>(), edges.end<uint8_t>());
    return edge_vec;
}

extern "C"
{
    void app_main(void)
    {
        int W = 160;
        int H = 120;
        std::vector<uint8_t> img_vec(image_2, image_2 + sizeof(image_2) / sizeof(image_2[0]));

        // Đo thời gian OpenCV Canny
        uint32_t t1 = esp_timer_get_time();
        auto edges_opencv = canny_edges(img_vec, W, H, 30, 90);
        uint32_t t2 = esp_timer_get_time();
        auto lane_lines_opencv = find_left_right_points(edges_opencv, W, H, 0.5f, 40);
        ESP_LOGE(TAG, "[OpenCV] Lane lines detected: %f", lane_lines_opencv.err_norm);
        ESP_LOGI(TAG, "[OpenCV] Canny time: %d us", (int)(t2 - t1));

        // Đo thời gian custom Canny
        t1 = esp_timer_get_time();
        auto edges_custom = canny_pipeline(image_2, W, H, 30, 90);
        t2 = esp_timer_get_time();
        auto lane_lines_custom = find_left_right_points(edges_custom, W, H, 0.5f, 40);
        ESP_LOGE(TAG, "[Custom] Lane lines detected: %f", lane_lines_custom.err_norm);
        ESP_LOGI(TAG, "[Custom] Canny time: %d us", (int)(t2 - t1));

        while (1)
        {
            vTaskDelay(1000 / portTICK_PERIOD_MS);
        }
    }
}
