#pragma once
/*
 * Ảnh test để chạy mô hình phát hiện hạt cà phê trên MCU.
 * Sinh bởi Code/07_Deploy/Export_Deploy.ipynb (04_Train_2class_clean/E1_clean, esp32p4), không sửa tay.
 *
 * Tọa độ box (nhãn và kết quả mong đợi) tính theo pixel của ảnh RGB888 (width x height).
 * Kết quả mong đợi: mô phỏng INT8 bằng esp-ppq + coffee::postprocess với score_thr 0.25, nms 0.7,
 * top_k 100, tau 0.8.
 */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float x1, y1, x2, y2;
    int cls;          /* 0 = good, 1 = defect */
    float score;      /* max(p_good, p_defect); bằng 1 với nhãn */
    float p_defect;   /* bằng cls với nhãn */
} coffee_box_t;

typedef struct {
    const char *name;            /* tên file gốc trong bộ test */
    int width, height;           /* kích thước ảnh rgb888 */
    int orig_width, orig_height; /* kích thước ảnh gốc */
    const uint8_t *rgb888;       /* width * height * 3 */
    const int8_t *input;         /* 320 * 320 * 3, INT8 NHWC đã letterbox + lượng tử */
    int border_left, border_top; /* viền letterbox khi đưa ảnh rgb888 vào khung 320x320 */
    const coffee_box_t *gt;
    int num_gt;
    const coffee_box_t *expected;
    int num_expected;
} coffee_test_image_t;

extern const coffee_test_image_t coffee_test_images[];
extern const int coffee_num_test_images;

extern const uint8_t coffee_test_0_rgb888[204480];
extern const int8_t coffee_test_0_input[307200];
extern const uint8_t coffee_test_1_rgb888[204480];
extern const int8_t coffee_test_1_input[307200];
extern const uint8_t coffee_test_2_rgb888[204480];
extern const int8_t coffee_test_2_input[307200];
extern const uint8_t coffee_test_3_rgb888[204480];
extern const int8_t coffee_test_3_input[307200];

#ifdef __cplusplus
}
#endif
