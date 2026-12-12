#pragma once
/*
 * Tiền xử lý ảnh cho mô hình phát hiện hạt cà phê, thuần C++ (không phụ thuộc ESP-DL).
 *
 * Trên ESP32 nên dùng dl::image::ImagePreprocessor (xem Documents/README.md, mục 3); hàm ở đây dùng khi:
 *   - đối chiếu với dữ liệu trong Data/ (tensor input INT8 của ảnh test), hoặc
 *   - chạy mô hình bằng một runtime khác / tự quản lý bộ đệm input.
 *
 * Input của mô hình: tensor INT8 [1, 320, 320, 3], layout NHWC, thứ tự kênh RGB, exponent -7:
 *   q = clamp(round(pixel / 255 * 2^7), -128, 127)        (pixel 0..255 -> q 0..127)
 * Ảnh được letterbox: thu nhỏ giữ tỉ lệ để cạnh dài = 320, phần thừa tô màu (114, 114, 114), ảnh nằm giữa.
 */
#include <cstdint>

#include "coffee_postprocess.hpp"

namespace coffee {

/** Lượng tử một giá trị pixel 0..255 về int8 theo exponent của input (giống ImagePreprocessor với mean 0, std 255). */
int8_t quantize_pixel(uint8_t pixel, int input_exp);

/**
 * Letterbox + chuẩn hóa + lượng tử ảnh RGB888 (từng pixel 3 byte R, G, B) vào bộ đệm input của mô hình.
 *
 * Thu phóng bằng nearest neighbor như ESP-DL. Khi ảnh nguồn đã có cạnh dài bằng dst (ví dụ 320x213), không có
 * thu phóng và kết quả trùng từng bit với tiền xử lý dùng khi lượng tử/đánh giá bằng Python.
 *
 * @param dst  bộ đệm dst_w * dst_h * 3 phần tử int8 (NHWC)
 * @return thông tin letterbox để đổi box về ảnh nguồn
 */
Letterbox letterbox_quantize_rgb888(const uint8_t *rgb,
                                    int src_w,
                                    int src_h,
                                    int8_t *dst,
                                    int dst_w,
                                    int dst_h,
                                    int input_exp,
                                    uint8_t pad_value = 114);

} // namespace coffee
