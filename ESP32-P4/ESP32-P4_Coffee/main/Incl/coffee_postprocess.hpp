#pragma once
/*
 * Hậu xử lý YOLO11 cho mô hình phát hiện hạt cà phê (2 lớp: good, defect).
 *
 * Thuần C++ (không phụ thuộc ESP-DL) để chạy được cả trên MCU lẫn trên PC.
 * Đầu vào là 6 tensor INT8 layout NHWC mà mô hình .espdl trả về:
 *   box0  [1, 40, 40, 64]  score0 [1, 40, 40, 2]   stride 8
 *   box1  [1, 20, 20, 64]  score1 [1, 20, 20, 2]   stride 16
 *   box2  [1, 10, 10, 64]  score2 [1, 10, 10, 2]   stride 32
 * (kích thước ứng với input 320x320). Giá trị thực = int8 * 2^exponent.
 *
 * Các bước giống hệt phần đánh giá bằng Python (Code/common/coffee_eval.py):
 *   1. Mỗi ô lưới: p_good = sigmoid(score[0]), p_defect = sigmoid(score[1]), conf = max(p_good, p_defect).
 *      Giữ ô có conf >= score_thr.
 *   2. Giải mã box bằng DFL: mỗi cạnh (trái, trên, phải, dưới) có 16 bin, khoảng cách = sum(i * softmax(bin)_i).
 *      x1 = (x + 0.5 - d_left) * stride, y1 = (y + 0.5 - d_top) * stride, x2/y2 tương tự với d_right/d_bottom.
 *   3. NMS không phân biệt lớp (mỗi hạt một box), IoU > nms_thr thì bỏ, giữ tối đa top_k box.
 *   4. Quyết định lớp: defect nếu p_defect / (p_good + p_defect) >= tau (tau <= 0: lấy lớp có xác suất lớn hơn).
 *   5. Đổi tọa độ từ ảnh letterbox 320x320 về ảnh gốc và kẹp trong [0, width] x [0, height].
 */
#include <cstdint>
#include <vector>

namespace coffee {

enum ClassId { CLASS_GOOD = 0, CLASS_DEFECT = 1, NUM_CLASSES = 2 };
static constexpr int REG_MAX = 16;   // số bin DFL mỗi cạnh
static constexpr int NUM_HEADS = 3;  // P3, P4, P5

inline const char *class_name(int cls)
{
    return cls == CLASS_DEFECT ? "defect" : "good";
}

/** Một output head của mô hình (box và score cùng stride). Con trỏ trỏ thẳng vào bộ nhớ output của mô hình. */
struct HeadOutput {
    const int8_t *box;    // [h, w, 4 * REG_MAX], NHWC
    const int8_t *score;  // [h, w, NUM_CLASSES], NHWC, logit chưa qua sigmoid
    int h, w;
    int box_exp;          // exponent lượng tử của box   (giá trị thực = q * 2^box_exp)
    int score_exp;        // exponent lượng tử của score
    int stride;           // 8, 16, 32
};

/** Phép letterbox đã áp dụng lên ảnh nguồn: tọa độ_gốc = (tọa độ_letterbox - border) * inv_scale. */
struct Letterbox {
    float inv_scale_x = 1.f;
    float inv_scale_y = 1.f;
    int border_left = 0;
    int border_top = 0;
    int src_w = 0;  // kích thước ảnh nguồn, dùng để kẹp box
    int src_h = 0;
};

struct PostprocessParams {
    float score_thr = 0.25f;  // ngưỡng conf = max(p_good, p_defect)
    float nms_thr = 0.7f;     // IoU NMS
    int top_k = 100;          // số hạt tối đa mỗi ảnh
    float tau = 0.f;          // > 0: luật tau; <= 0: argmax
};

struct Detection {
    float x1, y1, x2, y2;  // pixel trên ảnh nguồn
    float score;           // max(p_good, p_defect)
    float p_good;
    float p_defect;
    float defect_share;    // p_defect / (p_good + p_defect)
    int cls;               // CLASS_GOOD hoặc CLASS_DEFECT
};

/**
 * Tính letterbox giống dl::image::ImagePreprocessor (ESP-DL) và LetterBox của Ultralytics
 * khi ảnh nguồn được thu nhỏ/phóng to giữ tỉ lệ vào khung dst_w x dst_h.
 */
Letterbox make_letterbox(int src_w, int src_h, int dst_w, int dst_h);

/** Toàn bộ hậu xử lý. Kết quả sắp theo score giảm dần. */
void postprocess(const HeadOutput heads[NUM_HEADS],
                 const Letterbox &lb,
                 const PostprocessParams &params,
                 std::vector<Detection> &out);

/** Quyết định lớp theo luật tau (hoặc argmax nếu tau <= 0). */
int decide_class(float p_good, float p_defect, float tau);

} // namespace coffee
