
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "coffee_detector.hpp"
#include "coffee_model_config.h"
#include "coffee_test_images.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "coffee_main";

/* Cấu hình chạy thử */
#define RUN_MODEL_TEST 1 /* model->test() với cặp input/output mẫu trong .espdl */
#define RUNS_PER_IMAGE 3 /* số lần chạy mỗi ảnh để lấy thời gian trung bình */
#define COORD_TOL 3.0f   /* px, theo README: kernel trên chip có thể làm tròn khác esp-ppq */
#define PROB_TOL 0.08f
#define MATCH_IOU 0.5f

/* Tối ưu tốc độ */
#define MODEL_INTERNAL_KB 128 /* SRAM cho tensor trung gian mỗi mô hình; 0 = tất cả trong PSRAM (để so sánh) */
#define PROFILE_LAYERS 0      /* 1: in thời gian từng layer lúc khởi tạo */

/* Pipeline 2 task: một task chỉ suy luận, một task tiền xử lý + hậu xử lý + kiểm tra + log */
#define INFER_CORE 1
#define INFER_PRIO 5
#define INFER_STACK (16 * 1024)
#define PROCESS_CORE 0
#define PROCESS_PRIO 4
#define PROCESS_STACK (12 * 1024)

/* Output thô tham chiếu, nhúng bằng EMBED_FILES */
#define REF_DECL(k, n)                                                                       \
    extern const int8_t ref_##k##_##n##_start[] asm("_binary_test_" #k "_" #n "_bin_start"); \
    extern const int8_t ref_##k##_##n##_end[] asm("_binary_test_" #k "_" #n "_bin_end");
#define REF_DECL_IMAGE(k) \
    REF_DECL(k, box0)     \
    REF_DECL(k, score0)   \
    REF_DECL(k, box1)     \
    REF_DECL(k, score1)   \
    REF_DECL(k, box2) REF_DECL(k, score2)
REF_DECL_IMAGE(0)
REF_DECL_IMAGE(1)
REF_DECL_IMAGE(2)
REF_DECL_IMAGE(3)

struct RefBuf
{
    const int8_t *start, *end;
};
struct RefImage
{
    RefBuf box[coffee::NUM_HEADS], score[coffee::NUM_HEADS];
};
#define REF_IMAGE(k)                                            \
    {                                                           \
        {{ref_##k##_box0_start, ref_##k##_box0_end},            \
         {ref_##k##_box1_start, ref_##k##_box1_end},            \
         {ref_##k##_box2_start, ref_##k##_box2_end}},           \
        {                                                       \
            {ref_##k##_score0_start, ref_##k##_score0_end},     \
                {ref_##k##_score1_start, ref_##k##_score1_end}, \
            {                                                   \
                ref_##k##_score2_start, ref_##k##_score2_end    \
            }                                                   \
        }                                                       \
    }
static const RefImage REF_OUTPUTS[] = {REF_IMAGE(0), REF_IMAGE(1), REF_IMAGE(2), REF_IMAGE(3)};
static const int NUM_REF = sizeof(REF_OUTPUTS) / sizeof(REF_OUTPUTS[0]);

/** Kết quả của một ảnh. Các số đếm theo lớp dùng chỉ số coffee::CLASS_GOOD / CLASS_DEFECT. */
struct ImageResult
{
    float pre_ms = 0.f, infer_ms = 0.f, post_ms = 0.f;
    int num_dets = 0;
    int dets_per_class[coffee::NUM_CLASSES] = {};
    int gt_total = 0, gt_found = 0, cls_ok = 0;
    int gt_per_class[coffee::NUM_CLASSES] = {};
    int cls_ok_per_class[coffee::NUM_CLASSES] = {};
    bool input_ok = false;
    int raw_ok = 0, raw_total = 0;
    float max_coord_err = 0.f, max_prob_err = 0.f;
    bool ref_ok = false; // khớp kết quả mong đợi của esp-ppq
};

static float ratio(int a, int b)
{
    return b ? (float)a / b : 0.f;
}

static int count_mismatch(const int8_t *a, const int8_t *b, int n)
{
    int m = 0;
    for (int i = 0; i < n; i++)
    {
        m += a[i] != b[i];
    }
    return m;
}

static float iou(const coffee::Detection &d, const coffee_box_t &b)
{
    float iw = std::min(d.x2, b.x2) - std::max(d.x1, b.x1);
    float ih = std::min(d.y2, b.y2) - std::max(d.y1, b.y1);
    if (iw <= 0.f || ih <= 0.f)
    {
        return 0.f;
    }
    float inter = iw * ih;
    return inter / ((d.x2 - d.x1) * (d.y2 - d.y1) + (b.x2 - b.x1) * (b.y2 - b.y1) - inter);
}

/** Ghép tham lam theo IoU; match[j] = chỉ số detection ghép với box j, -1 nếu không có. */
static std::vector<int> match_boxes(const std::vector<coffee::Detection> &dets, const coffee_box_t *ref, int n)
{
    std::vector<int> match(n, -1);
    std::vector<bool> used(dets.size(), false);
    for (int j = 0; j < n; j++)
    {
        float best = MATCH_IOU;
        for (size_t i = 0; i < dets.size(); i++)
        {
            float v = used[i] ? 0.f : iou(dets[i], ref[j]);
            if (v >= best)
            {
                best = v;
                match[j] = (int)i;
            }
        }
        if (match[j] >= 0)
        {
            used[match[j]] = true;
        }
    }
    return match;
}

/** So 6 output thô với esp-ppq; trả về số tensor trùng từng bit. */
static int check_raw_outputs(coffee::CoffeeDetector &det, int k, int &total)
{
    total = 2 * coffee::NUM_HEADS;
    if (k >= NUM_REF)
    {
        return 0;
    }
    int ok = 0;
    for (int i = 0; i < coffee::NUM_HEADS; i++)
    {
        const coffee::HeadOutput &h = det.head(i);
        const int nb = h.h * h.w * 4 * coffee::REG_MAX, ns = h.h * h.w * coffee::NUM_CLASSES;
        const RefBuf &rb = REF_OUTPUTS[k].box[i], &rs = REF_OUTPUTS[k].score[i];
        ok += rb.end - rb.start == nb && count_mismatch(h.box, rb.start, nb) == 0;
        ok += rs.end - rs.start == ns && count_mismatch(h.score, rs.start, ns) == 0;
    }
    return ok;
}

/** Tính độ chính xác so với nhãn và so với kết quả mong đợi của esp-ppq. */
static void evaluate_image(int k, const std::vector<coffee::Detection> &dets, ImageResult &r)
{
    const coffee_test_image_t &t = coffee_test_images[k];
    r.num_dets = (int)dets.size();
    for (const coffee::Detection &d : dets)
    {
        r.dets_per_class[d.cls]++;
    }

    r.gt_total = t.num_gt;
    std::vector<int> g = match_boxes(dets, t.gt, t.num_gt);
    for (int j = 0; j < t.num_gt; j++)
    {
        r.gt_per_class[t.gt[j].cls]++;
        if (g[j] >= 0)
        {
            r.gt_found++;
            if (dets[g[j]].cls == t.gt[j].cls)
            {
                r.cls_ok++;
                r.cls_ok_per_class[t.gt[j].cls]++;
            }
        }
    }

    std::vector<int> m = match_boxes(dets, t.expected, t.num_expected);
    bool all_matched = r.num_dets == t.num_expected;
    for (int j = 0; j < t.num_expected; j++)
    {
        if (m[j] < 0 || dets[m[j]].cls != t.expected[j].cls)
        {
            all_matched = false;
            continue;
        }
        const coffee::Detection &d = dets[m[j]];
        const coffee_box_t &e = t.expected[j];
        r.max_coord_err = std::max({r.max_coord_err,
                                    std::fabs(d.x1 - e.x1),
                                    std::fabs(d.y1 - e.y1),
                                    std::fabs(d.x2 - e.x2),
                                    std::fabs(d.y2 - e.y2)});
        r.max_prob_err = std::max({r.max_prob_err, std::fabs(d.score - e.score), std::fabs(d.p_defect - e.p_defect)});
    }
    r.ref_ok = all_matched && r.max_coord_err <= COORD_TOL && r.max_prob_err <= PROB_TOL;
}

static void print_image(int k, const std::vector<coffee::Detection> &dets, const ImageResult &r)
{
    const coffee_test_image_t &t = coffee_test_images[k];
    printf("\n[Ảnh %d] %.8s %dx%d | tiền xử lý %.2f ms | suy luận %.1f ms | hậu xử lý %.2f ms | tổng %.1f ms\n",
           k,
           t.name,
           t.width,
           t.height,
           r.pre_ms,
           r.infer_ms,
           r.post_ms,
           r.pre_ms + r.infer_ms + r.post_ms);
    /* Mỗi box một dòng "BOX,ảnh,stt,class_id,class,score,x1,y1,x2,y2" (pixel trên ảnh RGB888 width x height),
     * tools/draw_boxes.py đọc các dòng này từ log để vẽ box */
    for (size_t i = 0; i < dets.size(); i++)
    {
        const coffee::Detection &d = dets[i];
        printf("  BOX,%d,%d,%d,%s,%.3f,%.1f,%.1f,%.1f,%.1f\n",
               k,
               (int)i,
               d.cls,
               coffee::class_name(d.cls),
               d.score,
               d.x1,
               d.y1,
               d.x2,
               d.y2);
    }
    printf("  Kết quả  : %d hạt (good %d, defect %d)\n",
           r.num_dets,
           r.dets_per_class[coffee::CLASS_GOOD],
           r.dets_per_class[coffee::CLASS_DEFECT]);
    printf("  Chính xác: recall %d/%d (%.2f) | precision %d/%d (%.2f) | đúng lớp %d/%d (%.2f)\n",
           r.gt_found,
           r.gt_total,
           ratio(r.gt_found, r.gt_total),
           r.gt_found,
           r.num_dets,
           ratio(r.gt_found, r.num_dets),
           r.cls_ok,
           r.gt_found,
           ratio(r.cls_ok, r.gt_found));
    printf("  Kiểm tra : input %s | output thô %d/%d trùng bit | so với PC: box %.2f px, xác suất %.3f -> %s\n",
           r.input_ok ? "OK" : "KHÁC",
           r.raw_ok,
           r.raw_total,
           r.max_coord_err,
           r.max_prob_err,
           r.ref_ok ? "PASS" : "FAIL");
}

static void print_summary(const std::vector<ImageResult> &res, bool model_test_ok, float pipeline_fps)
{
    ImageResult sum;
    int ref_pass = 0, raw_exact = 0;
    printf("\n=== Tổng kết: %d ảnh, %d lần/ảnh ===\n", (int)res.size(), RUNS_PER_IMAGE);
    printf(" Ảnh | Tiền xử lý | Suy luận | Hậu xử lý |  Tổng    | Hạt | Recall | Precision | Đúng lớp | PC\n");
    for (size_t k = 0; k < res.size(); k++)
    {
        const ImageResult &r = res[k];
        printf("  %2d | %7.2f ms | %5.1f ms | %6.2f ms | %5.1f ms | %3d |  %.2f  |   %.2f    |   %.2f   | %s\n",
               (int)k,
               r.pre_ms,
               r.infer_ms,
               r.post_ms,
               r.pre_ms + r.infer_ms + r.post_ms,
               r.num_dets,
               ratio(r.gt_found, r.gt_total),
               ratio(r.gt_found, r.num_dets),
               ratio(r.cls_ok, r.gt_found),
               r.ref_ok ? "OK" : "FAIL");
        sum.pre_ms += r.pre_ms;
        sum.infer_ms += r.infer_ms;
        sum.post_ms += r.post_ms;
        sum.num_dets += r.num_dets;
        sum.gt_total += r.gt_total;
        sum.gt_found += r.gt_found;
        sum.cls_ok += r.cls_ok;
        for (int c = 0; c < coffee::NUM_CLASSES; c++)
        {
            sum.gt_per_class[c] += r.gt_per_class[c];
            sum.cls_ok_per_class[c] += r.cls_ok_per_class[c];
        }
        ref_pass += r.ref_ok;
        raw_exact += r.raw_ok == r.raw_total;
    }
    const float n = res.empty() ? 1.f : (float)res.size();
    const float total_ms = (sum.pre_ms + sum.infer_ms + sum.post_ms) / n;
    printf("  TB | %7.2f ms | %5.1f ms | %6.2f ms | %5.1f ms |\n",
           sum.pre_ms / n,
           sum.infer_ms / n,
           sum.post_ms / n,
           total_ms);
    printf(" FPS         : pipeline 2 task %.2f FPS (đo thực tế) | nếu chạy nối tiếp %.2f FPS\n",
           pipeline_fps,
           total_ms > 0.f ? 1000.f / total_ms : 0.f);

    const int g = coffee::CLASS_GOOD, d = coffee::CLASS_DEFECT;
    printf(" Độ chính xác: recall %d/%d (%.2f) | precision %d/%d (%.2f) | đúng lớp %d/%d (%.2f)\n",
           sum.gt_found,
           sum.gt_total,
           ratio(sum.gt_found, sum.gt_total),
           sum.gt_found,
           sum.num_dets,
           ratio(sum.gt_found, sum.num_dets),
           sum.cls_ok,
           sum.gt_found,
           ratio(sum.cls_ok, sum.gt_found));
    printf(" Theo lớp    : good %d/%d (%.2f) | defect %d/%d (%.2f)   (hạt được phân đúng lớp / hạt có nhãn)\n",
           sum.cls_ok_per_class[g],
           sum.gt_per_class[g],
           ratio(sum.cls_ok_per_class[g], sum.gt_per_class[g]),
           sum.cls_ok_per_class[d],
           sum.gt_per_class[d],
           ratio(sum.cls_ok_per_class[d], sum.gt_per_class[d]));
    printf(" Kiểm tra    : model->test %s | output thô trùng esp-ppq %d/%d ảnh | khớp kết quả PC %d/%d ảnh\n",
           RUN_MODEL_TEST ? (model_test_ok ? "PASS" : "FAIL") : "bỏ qua",
           raw_exact,
           (int)res.size(),
           ref_pass,
           (int)res.size());
}

/*
 * Pipeline 2 task:
 *
 *   process_task (lõi PROCESS_CORE)                 inference_task (lõi INFER_CORE)
 *   ---------------------------------               -------------------------------
 *   tiền xử lý frame n -> slot_buf[n % 2] -to_infer->  chờ outputs_free
 *                                                    chép slot vào tensor + model->run()
 *   (trong lúc đó tiền xử lý frame n + 1)            trả slot (slot_free)
 *   hậu xử lý frame n, kiểm tra output    <-to_post--
 *   trả output (outputs_free) ------------------------> chạy frame n + 1
 *   in kết quả
 *
 * Tiền xử lý ghi vào 2 bộ đệm riêng (không phải tensor input) nên chạy song song với suy luận. Mô hình chỉ có
 * một bộ output, nên frame n + 1 chỉ chạy sau khi hậu xử lý frame n xong (~2 ms).
 */
struct Frame
{
    int frame; // thứ tự frame, -1 = dừng task suy luận
    int image; // chỉ số ảnh test
    int slot;  // bộ đệm input đang dùng
    coffee::Letterbox lb;
    int64_t infer_us;
};

struct Pipeline
{
    coffee::CoffeeDetector *det;
    int8_t *slot_buf[2];
    QueueHandle_t to_infer, to_post;
    SemaphoreHandle_t slot_free;    // số slot input còn trống
    SemaphoreHandle_t outputs_free; // output của mô hình đã hậu xử lý xong, được phép ghi đè
};
static Pipeline s_pipe;

static void inference_task(void *arg)
{
    Frame f;
    while (xQueueReceive(s_pipe.to_infer, &f, portMAX_DELAY) == pdTRUE && f.frame >= 0)
    {
        xSemaphoreTake(s_pipe.outputs_free, portMAX_DELAY);
        f.infer_us = s_pipe.det->infer(s_pipe.slot_buf[f.slot]);
        xSemaphoreGive(s_pipe.slot_free);
        xQueueSend(s_pipe.to_post, &f, portMAX_DELAY);
    }
    vTaskDelete(NULL);
}

static void process_task(void *arg)
{
    const int input_size = COFFEE_INPUT_W * COFFEE_INPUT_H * 3;
    const int total = coffee_num_test_images * RUNS_PER_IMAGE;
    std::vector<ImageResult> results(coffee_num_test_images);
    std::vector<coffee::Detection> dets;

    /* Tiền xử lý frame n vào slot trống rồi gửi cho task suy luận */
    auto submit = [&](int n)
    {
        Frame f = {n, n / RUNS_PER_IMAGE, n % 2, {}, 0};
        const coffee_test_image_t &t = coffee_test_images[f.image];
        ImageResult &r = results[f.image];
        xSemaphoreTake(s_pipe.slot_free, portMAX_DELAY);
        const int64_t t0 = esp_timer_get_time();
        f.lb = s_pipe.det->preprocess_rgb888(t.rgb888, t.width, t.height, s_pipe.slot_buf[f.slot]);
        r.pre_ms += (esp_timer_get_time() - t0) / 1000.f / RUNS_PER_IMAGE;
        if (n % RUNS_PER_IMAGE == 0)
        {
            r.input_ok = f.lb.border_left == t.border_left && f.lb.border_top == t.border_top &&
                         count_mismatch(s_pipe.slot_buf[f.slot], t.input, input_size) == 0;
        }
        xQueueSend(s_pipe.to_infer, &f, portMAX_DELAY);
    };

    const int64_t t_start = esp_timer_get_time();
    int sent = 0;
    submit(sent++);
    for (int done = 0; done < total; done++)
    {
        if (sent < total)
        {
            submit(sent++); // chạy song song với suy luận frame trước
        }
        Frame f;
        xQueueReceive(s_pipe.to_post, &f, portMAX_DELAY);
        ImageResult &r = results[f.image];
        r.infer_ms += f.infer_us / 1000.f / RUNS_PER_IMAGE;

        const int64_t t0 = esp_timer_get_time();
        s_pipe.det->decode(f.lb, dets);
        r.post_ms += (esp_timer_get_time() - t0) / 1000.f / RUNS_PER_IMAGE;
        const bool last_run = f.frame % RUNS_PER_IMAGE == RUNS_PER_IMAGE - 1;
        if (last_run)
        {
            r.raw_ok = check_raw_outputs(*s_pipe.det, f.image, r.raw_total); // phải đọc trước khi trả output
        }
        xSemaphoreGive(s_pipe.outputs_free);

        if (last_run)
        {
            evaluate_image(f.image, dets, r);
            print_image(f.image, dets, r);
        }
    }
    const float wall_ms = (esp_timer_get_time() - t_start) / 1000.f;

    Frame stop = {-1, 0, 0, {}, 0};
    xQueueSend(s_pipe.to_infer, &stop, portMAX_DELAY);
    print_summary(results, s_pipe.det->model_test_passed(), total * 1000.f / wall_ms);
    vTaskDelete(NULL);
}

extern "C" void app_main(void)
{
    coffee::CoffeeDetector *det =
        new coffee::CoffeeDetector(RUN_MODEL_TEST != 0, MODEL_INTERNAL_KB * 1024, PROFILE_LAYERS != 0);
    if (!det->ok())
    {
        ESP_LOGE(TAG, "Khởi tạo mô hình thất bại");
        return;
    }

    s_pipe.det = det;
    for (int i = 0; i < 2; i++)
    {
        s_pipe.slot_buf[i] =
            (int8_t *)heap_caps_aligned_alloc(16, COFFEE_INPUT_W * COFFEE_INPUT_H * 3, MALLOC_CAP_SPIRAM);
    }
    s_pipe.to_infer = xQueueCreate(2, sizeof(Frame));
    s_pipe.to_post = xQueueCreate(2, sizeof(Frame));
    s_pipe.slot_free = xSemaphoreCreateCounting(2, 2);
    s_pipe.outputs_free = xSemaphoreCreateBinary();
    if (!s_pipe.slot_buf[0] || !s_pipe.slot_buf[1] || !s_pipe.to_infer || !s_pipe.to_post || !s_pipe.slot_free ||
        !s_pipe.outputs_free)
    {
        ESP_LOGE(TAG, "Không cấp phát được bộ đệm / queue của pipeline");
        return;
    }
    xSemaphoreGive(s_pipe.outputs_free); // chưa có output nào cần giữ

    ESP_LOGI(TAG,
             "Mô hình sẵn sàng. PSRAM trống %u KB, RAM trong trống %u KB",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));

    xTaskCreatePinnedToCore(inference_task, "inference", INFER_STACK, NULL, INFER_PRIO, NULL, INFER_CORE);
    xTaskCreatePinnedToCore(process_task, "process", PROCESS_STACK, NULL, PROCESS_PRIO, NULL, PROCESS_CORE);
}
