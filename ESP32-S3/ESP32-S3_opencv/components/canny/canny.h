#pragma once
#include <vector>
#include <cstdint>

// Kết quả scanline
struct ScanlineResult
{
    int left_x;
    int right_x;
    int y;
    float err_norm;
    bool valid;
};

// Pipeline Canny edge detection
std::vector<uint8_t> canny_pipeline(const uint8_t *input, int W, int H,
                                    int low_thr, int high_thr);

// Hàm tìm trái/phải theo scanline kiểu VIA
ScanlineResult find_left_right_points(const std::vector<uint8_t> &edges,
                                      int W, int H,
                                      float y_ratio = 0.7f,
                                      int lane_width = 100);
