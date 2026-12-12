#include "coffee_preprocess.hpp"

#include <algorithm>
#include <cmath>

namespace coffee {

int8_t quantize_pixel(uint8_t pixel, int input_exp)
{
    // (pixel - mean) / std với mean = 0, std = 255, rồi chia cho scale 2^input_exp.
    // ESP-DL làm tròn nửa lên trên ESP32-S3, nửa về số chẵn trên ESP32-P4. Với exponent -7 không pixel nào
    // rơi đúng vào .5 (pixel * 128 / 255), nên hai cách cho cùng kết quả.
    float v = (float)pixel / 255.f * std::ldexp(1.f, -input_exp);
    int q = (int)std::floor(v + 0.5f);
    return (int8_t)std::min(127, std::max(-128, q));
}

Letterbox letterbox_quantize_rgb888(const uint8_t *rgb,
                                    int src_w,
                                    int src_h,
                                    int8_t *dst,
                                    int dst_w,
                                    int dst_h,
                                    int input_exp,
                                    uint8_t pad_value)
{
    int8_t lut[256];
    for (int i = 0; i < 256; i++) {
        lut[i] = quantize_pixel((uint8_t)i, input_exp);
    }
    const int8_t pad_q = lut[pad_value];

    Letterbox lb = make_letterbox(src_w, src_h, dst_w, dst_h);
    const int content_w = (int)std::lround(src_w / lb.inv_scale_x);
    const int content_h = (int)std::lround(src_h / lb.inv_scale_y);

    for (int y = 0; y < dst_h; y++) {
        int8_t *row = dst + (size_t)y * dst_w * 3;
        const int cy = y - lb.border_top;
        for (int x = 0; x < dst_w; x++) {
            const int cx = x - lb.border_left;
            int8_t *px = row + x * 3;
            if (cy < 0 || cy >= content_h || cx < 0 || cx >= content_w) {
                px[0] = px[1] = px[2] = pad_q;
                continue;
            }
            const int sx = std::min(src_w - 1, (int)(cx * lb.inv_scale_x));
            const int sy = std::min(src_h - 1, (int)(cy * lb.inv_scale_y));
            const uint8_t *s = rgb + ((size_t)sy * src_w + sx) * 3;
            px[0] = lut[s[0]];
            px[1] = lut[s[1]];
            px[2] = lut[s[2]];
        }
    }
    return lb;
}

} // namespace coffee
