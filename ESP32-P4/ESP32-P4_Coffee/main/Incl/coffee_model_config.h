#pragma once
/*
 * Cấu hình mô hình phát hiện hạt cà phê. Sinh bởi Code/07_Deploy/Export_Deploy.ipynb, không sửa tay.
 * Mô hình: 04_Train_2class_clean/E1_clean (YOLO11n), lượng tử percentile + bias_correct, chip esp32p4.
 */
#define COFFEE_TARGET "esp32p4"
#define COFFEE_INPUT_W 320
#define COFFEE_INPUT_H 320
#define COFFEE_PAD_VALUE 114
#define COFFEE_NUM_CLASSES 2            /* 0 = good, 1 = defect */

/* Ngưỡng mặc định */
#define COFFEE_SCORE_THR 0.25f        /* conf = max(p_good, p_defect) */
#define COFFEE_NMS_THR 0.7f
#define COFFEE_TOP_K 100
#define COFFEE_TAU 0.8f               /* defect nếu p_defect / (p_good + p_defect) >= tau, chọn trên val */

/* Exponent lượng tử của mô hình này (firmware nên đọc trực tiếp từ tensor lúc chạy; ở đây để tham khảo) */
#define COFFEE_EXP_IMAGES (-7)
#define COFFEE_EXP_BOX0 (-3)
#define COFFEE_EXP_SCORE0 (-1)
#define COFFEE_EXP_BOX1 (-3)
#define COFFEE_EXP_SCORE1 (-2)
#define COFFEE_EXP_BOX2 (-4)
#define COFFEE_EXP_SCORE2 (-3)

#ifdef __cplusplus
#include "coffee_postprocess.hpp"
namespace coffee {
inline PostprocessParams default_params()
{
    PostprocessParams p;
    p.score_thr = COFFEE_SCORE_THR;
    p.nms_thr = COFFEE_NMS_THR;
    p.top_k = COFFEE_TOP_K;
    p.tau = COFFEE_TAU;
    return p;
}
} // namespace coffee
#endif
