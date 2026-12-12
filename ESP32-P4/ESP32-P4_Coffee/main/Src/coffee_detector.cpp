#include "coffee_detector.hpp"

#include <cstring>

#include "coffee_model_config.h"
#include "coffee_preprocess.hpp"
#include "dl_image_preprocessor.hpp"
#include "dl_model_base.hpp"
#include "esp_log.h"
#include "esp_timer.h"

// Nhúng bằng target_add_aligned_binary_data trong main/CMakeLists.txt (căn 16 byte như ESP-DL yêu cầu)
extern const uint8_t coffee_model_espdl[] asm("_binary_coffee_model_espdl_start");

namespace coffee {

namespace {

const char *TAG = "coffee_det";
const char *BOX_NAMES[NUM_HEADS] = {"box0", "box1", "box2"};
const char *SCORE_NAMES[NUM_HEADS] = {"score0", "score1", "score2"};

bool shape_is(const dl::TensorBase *t, int h, int w, int c)
{
    return t->shape.size() == 4 && t->shape[0] == 1 && t->shape[1] == h && t->shape[2] == w && t->shape[3] == c;
}

} // namespace

CoffeeDetector::CoffeeDetector(bool run_model_test, int max_internal_size, bool profile_layers, dl::runtime_mode_t mode) :
    m_mode(mode), m_params(default_params())
{
    // ESP-DL cấp max_internal_size thành MỘT khối SRAM liền, sau khi chính nó đã cấp phát thêm trong lúc dựng mô hình,
    // nên không biết trước khối trống lớn nhất còn bao nhiêu. Dựng thất bại thì giảm một nửa và thử lại, tới 0
    // (mọi tensor trung gian trong PSRAM).
    for (;;) {
        m_model =
            new dl::Model((const char *)coffee_model_espdl, fbs::MODEL_LOCATION_IN_FLASH_RODATA, max_internal_size);
        if (m_model->get_input()) {
            break;
        }
        delete m_model;
        m_model = nullptr;
        if (max_internal_size == 0) {
            ESP_LOGE(TAG, "Dựng mô hình thất bại (xem lỗi cấp phát của ESP-DL ở trên)");
            return;
        }
        max_internal_size = max_internal_size >= 32 * 1024 ? max_internal_size / 2 : 0;
        ESP_LOGW(TAG, "Không đủ SRAM liền, dựng lại với max_internal_size = %d KB", max_internal_size / 1024);
    }
    ESP_LOGI(TAG, "Tensor trung gian: tối đa %d KB trong SRAM, còn lại trong PSRAM", max_internal_size / 1024);
    // test() và profile_module() phải gọi trước minimize(): minimize() xóa các tensor trung gian chúng cần
    if (run_model_test) {
        m_model_test_ok = m_model->test() == ESP_OK;
        ESP_LOGI(TAG, "model->test(): %s", m_model_test_ok ? "PASS" : "FAIL");
    }
    if (profile_layers) {
        m_model->profile_module(true);  // sắp layer theo thời gian giảm dần
    }
    m_model->minimize();

    m_input = m_model->get_input();
    if (!m_input || m_input->dtype != dl::DATA_TYPE_INT8 || !shape_is(m_input, COFFEE_INPUT_H, COFFEE_INPUT_W, 3)) {
        ESP_LOGE(TAG, "Input của mô hình không phải INT8 [1, %d, %d, 3]", COFFEE_INPUT_H, COFFEE_INPUT_W);
        return;
    }

    for (int i = 0; i < NUM_HEADS; i++) {
        dl::TensorBase *b = m_model->get_output(BOX_NAMES[i]);
        dl::TensorBase *s = m_model->get_output(SCORE_NAMES[i]);
        if (!b || !s || b->dtype != dl::DATA_TYPE_INT8 || s->dtype != dl::DATA_TYPE_INT8) {
            ESP_LOGE(TAG, "Thiếu output %s/%s hoặc không phải INT8", BOX_NAMES[i], SCORE_NAMES[i]);
            return;
        }
        const int h = s->shape[1], w = s->shape[2];
        if (!shape_is(b, h, w, 4 * REG_MAX) || !shape_is(s, h, w, NUM_CLASSES)) {
            ESP_LOGE(TAG, "Shape output head %d không đúng", i);
            return;
        }
        // Con trỏ data của output không đổi giữa các lần run(), nên chỉ cần lấy một lần
        m_heads[i] = {(const int8_t *)b->data,
                      (const int8_t *)s->data,
                      h,
                      w,
                      (int)b->exponent,
                      (int)s->exponent,
                      COFFEE_INPUT_H / h};
        ESP_LOGI(TAG,
                 "head %d: %dx%d stride %d, exp box %d score %d",
                 i,
                 h,
                 w,
                 m_heads[i].stride,
                 m_heads[i].box_exp,
                 m_heads[i].score_exp);
    }

    m_pre = new dl::image::ImagePreprocessor(m_model, {0, 0, 0}, {255, 255, 255});
    m_pre->enable_letterbox({COFFEE_PAD_VALUE, COFFEE_PAD_VALUE, COFFEE_PAD_VALUE});
    m_ok = true;
}

CoffeeDetector::~CoffeeDetector()
{
    delete m_pre;
    delete m_model;
}

const int8_t *CoffeeDetector::input_data() const
{
    return (const int8_t *)m_input->data;
}

int CoffeeDetector::input_exponent() const
{
    return (int)m_input->exponent;
}

Letterbox CoffeeDetector::preprocess(const dl::image::img_t &img)
{
    const int64_t t0 = esp_timer_get_time();
    m_pre->preprocess(img);
    Letterbox lb;
    lb.inv_scale_x = m_pre->get_resize_scale_x(true);
    lb.inv_scale_y = m_pre->get_resize_scale_y(true);
    lb.border_left = m_pre->get_border_left();
    lb.border_top = m_pre->get_border_top();
    lb.src_w = img.width;
    lb.src_h = img.height;
    m_timing.preprocess_us = esp_timer_get_time() - t0;
    return lb;
}

void CoffeeDetector::detect(const dl::image::img_t &img, std::vector<Detection> &out)
{
    const Letterbox lb = preprocess(img);
    infer_and_postprocess(lb, out);
}

void CoffeeDetector::detect_quantized(const int8_t *input, const Letterbox &lb, std::vector<Detection> &out)
{
    const int64_t t0 = esp_timer_get_time();
    memcpy(m_input->data, input, m_input->get_size() * m_input->get_dtype_bytes());
    m_timing.preprocess_us = esp_timer_get_time() - t0;
    infer_and_postprocess(lb, out);
}

Letterbox CoffeeDetector::preprocess_rgb888(const uint8_t *rgb, int width, int height, int8_t *dst) const
{
    // Thu phóng nearest neighbor như ImagePreprocessor; ảnh có cạnh dài 320 cho kết quả trùng từng byte
    return letterbox_quantize_rgb888(
        rgb, width, height, dst, COFFEE_INPUT_W, COFFEE_INPUT_H, input_exponent(), COFFEE_PAD_VALUE);
}

int64_t CoffeeDetector::infer(const int8_t *input)
{
    const int64_t t0 = esp_timer_get_time();
    memcpy(m_input->data, input, m_input->get_size() * m_input->get_dtype_bytes());
    m_model->run(m_mode);
    return esp_timer_get_time() - t0;
}

void CoffeeDetector::decode(const Letterbox &lb, std::vector<Detection> &out) const
{
    postprocess(m_heads, lb, m_params, out);
}

void CoffeeDetector::infer_and_postprocess(const Letterbox &lb, std::vector<Detection> &out)
{
    const int64_t t0 = esp_timer_get_time();
    m_model->run(m_mode);
    const int64_t t1 = esp_timer_get_time();
    postprocess(m_heads, lb, m_params, out);
    const int64_t t2 = esp_timer_get_time();
    m_timing.inference_us = t1 - t0;
    m_timing.postprocess_us = t2 - t1;
}

} // namespace coffee
