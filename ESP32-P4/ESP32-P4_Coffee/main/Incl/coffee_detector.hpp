#pragma once
/*
 * Bộ phát hiện hạt cà phê trên ESP32-P4: ghép mô hình .espdl (ESP-DL) với tiền/hậu xử lý của coffee_*.hpp.
 *
 *   coffee::CoffeeDetector det;              // nạp mô hình nhúng trong flash (Model/coffee_model.espdl)
 *   det.detect(img, dets);                   // ảnh RGB888/RGB565... kích thước bất kỳ -> box trên ảnh gốc
 *   det.detect_quantized(input, lb, dets);   // tensor INT8 320x320x3 đã letterbox sẵn (ảnh test trong Data/)
 *
 * Exponent của input/output được đọc từ tensor lúc chạy, không dùng giá trị hard-code trong coffee_model_config.h.
 */
#include <cstdint>
#include <vector>

#include "coffee_postprocess.hpp"
#include "dl_define.hpp"
#include "dl_image_define.hpp"

namespace dl {
class Model;
class TensorBase;
namespace image {
class ImagePreprocessor;
}
} // namespace dl

namespace coffee {

struct DetectTiming {
    int64_t preprocess_us = 0;
    int64_t inference_us = 0;
    int64_t postprocess_us = 0;
};

class CoffeeDetector {
public:
    /**
     * @param run_model_test  gọi dl::Model::test() (so với cặp input/output mẫu esp-ppq nhúng trong .espdl)
     *                        trước minimize(); tốn thêm vài trăm ms lúc khởi tạo
     * @param max_internal_size  byte RAM trong (SRAM) cho tensor trung gian; 0 = tất cả nằm trong PSRAM.
     *                        SRAM nhanh hơn PSRAM nhưng chỉ còn vài trăm KB, ESP-DL ưu tiên tensor nhỏ vào đó
     * @param profile_layers  in thời gian từng layer (model->profile_module) trước minimize(), để tìm layer chậm
     * @param mode            ESP-DL 3.3.14 chưa dùng tham số này trong kernel: mọi layer chạy trên lõi gọi run()
     */
    explicit CoffeeDetector(bool run_model_test = false,
                            int max_internal_size = 0,
                            bool profile_layers = false,
                            dl::runtime_mode_t mode = dl::RUNTIME_MODE_SINGLE_CORE);
    ~CoffeeDetector();

    CoffeeDetector(const CoffeeDetector &) = delete;
    CoffeeDetector &operator=(const CoffeeDetector &) = delete;

    /** Mô hình nạp được và input/output đúng shape mong đợi. */
    bool ok() const { return m_ok; }
    /** Kết quả model->test(); luôn true nếu không bật run_model_test. */
    bool model_test_passed() const { return m_model_test_ok; }

    /** Letterbox + lượng tử bằng ImagePreprocessor, chạy mô hình, hậu xử lý. */
    void detect(const dl::image::img_t &img, std::vector<Detection> &out);

    /** Chép tensor INT8 đã tiền xử lý sẵn vào input của mô hình (bỏ qua ImagePreprocessor). */
    void detect_quantized(const int8_t *input, const Letterbox &lb, std::vector<Detection> &out);

    /** Chỉ chạy ImagePreprocessor (ghi vào tensor input), trả về letterbox đã áp dụng. */
    Letterbox preprocess(const dl::image::img_t &img);

    /** Chạy mô hình + hậu xử lý trên tensor input hiện tại (sau preprocess()). */
    void run(const Letterbox &lb, std::vector<Detection> &out) { infer_and_postprocess(lb, out); }

    /*
     * API tách 3 giai đoạn cho pipeline nhiều task. Không đụng tới tensor của mô hình, nên preprocess_rgb888()
     * chạy được song song với infer(); decode() đọc output nên phải xong trước lần infer() kế tiếp.
     */
    /** Letterbox + lượng tử ảnh RGB888 vào bộ đệm riêng dst (320 x 320 x 3 int8), không ghi vào tensor. */
    Letterbox preprocess_rgb888(const uint8_t *rgb, int width, int height, int8_t *dst) const;
    /** Chép input vào tensor rồi chạy mô hình; trả về thời gian (us). */
    int64_t infer(const int8_t *input);
    /** Hậu xử lý output của lần infer() gần nhất. */
    void decode(const Letterbox &lb, std::vector<Detection> &out) const;

    PostprocessParams &params() { return m_params; }
    const DetectTiming &timing() const { return m_timing; }
    const HeadOutput &head(int i) const { return m_heads[i]; }
    const int8_t *input_data() const;
    int input_exponent() const;

private:
    void infer_and_postprocess(const Letterbox &lb, std::vector<Detection> &out);

    dl::Model *m_model = nullptr;
    dl::image::ImagePreprocessor *m_pre = nullptr;
    dl::TensorBase *m_input = nullptr;
    dl::runtime_mode_t m_mode;
    HeadOutput m_heads[NUM_HEADS] = {};
    PostprocessParams m_params;
    DetectTiming m_timing;
    bool m_ok = false;
    bool m_model_test_ok = true;
};

} // namespace coffee
