#include "model_bench.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/micro/micro_profiler_interface.h"
#include "tensorflow/lite/schema/schema_generated.h"

#include "alexnet_model.h"
#include "lenet_model.h"
#include "mobilenet_model.h"
#include "resnet_model.h"

#include "test_class_0.h"
#include "test_class_1.h"
#include "test_class_2.h"
#include "test_class_3.h"
#include "test_class_4.h"
#include "test_class_5.h"
#include "test_class_6.h"
#include "test_class_7.h"
#include "test_class_8.h"
#include "test_class_9.h"

namespace {

constexpr size_t kArenaSize = 160 * 1024;
constexpr int kClasses = 10;
constexpr int kPerClass = 100;
constexpr int kPixels = 784;
constexpr int kMaxLayers = 24;
constexpr double kCyclesPerUs = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;

using Image = unsigned char[kPixels];
const Image *const kImages[kClasses] = {
    test_class_0, test_class_1, test_class_2, test_class_3, test_class_4,
    test_class_5, test_class_6, test_class_7, test_class_8, test_class_9,
};
static_assert(sizeof(test_class_0) == kPerClass * kPixels, "unexpected image array size");

struct ModelInfo {
    const char *name;
    const unsigned char *data;
    unsigned int len;
};

const ModelInfo kModels[] = {
    {"lenet", lenet_model_data, lenet_model_data_len},
    {"alexnet", alexnet_model_data, alexnet_model_data_len},
    {"mobilenet", mobilenet_model_data, mobilenet_model_data_len},
    {"resnet", resnet_model_data, resnet_model_data_len},
};
constexpr int kModelCount = sizeof(kModels) / sizeof(kModels[0]);

// Per-op timing: one event per op per Invoke(), in execution order.
class LayerProfiler : public tflite::MicroProfilerInterface {
public:
    void Reset() {
        n_ = 0;
        count_ = 0;
        memset(sum_, 0, sizeof(sum_));
    }
    void StartInvoke() { n_ = 0; }
    uint32_t BeginEvent(const char *tag) override {
        if (n_ >= kMaxLayers) return UINT32_MAX;
        tag_[n_] = tag;
        t0_[n_] = esp_cpu_get_cycle_count();
        if (n_ + 1 > count_) count_ = n_ + 1;
        return n_++;
    }
    void EndEvent(uint32_t h) override {
        if (h < kMaxLayers) sum_[h] += (uint32_t)(esp_cpu_get_cycle_count() - t0_[h]);
    }
    int count() const { return count_; }
    const char *tag(int i) const { return tag_[i]; }
    uint64_t cycles(int i) const { return sum_[i]; }

private:
    const char *tag_[kMaxLayers] = {};
    uint32_t t0_[kMaxLayers] = {};
    uint64_t sum_[kMaxLayers] = {};
    uint32_t n_ = 0;
    int count_ = 0;
};

struct ModelResult {
    bool ok = false;
    uint32_t arena_used = 0;
    int confusion[kClasses][kClasses] = {};
    int correct = 0;
    int total = 0;
    uint64_t classify_cycles = 0;  // quantized input -> Invoke -> argmax
    uint64_t frame_cycles = 0;     // raw 8-bit frame -> quantize -> Invoke -> argmax
    uint32_t classify_min = UINT32_MAX;
    uint32_t classify_max = 0;
    int layers = 0;
    const char *layer_tag[kMaxLayers] = {};
    uint64_t layer_cycles[kMaxLayers] = {};
};

ModelResult g_results[kModelCount];
LayerProfiler g_profiler;

using OpResolver = tflite::MicroMutableOpResolver<11>;

bool RegisterOps(OpResolver &r) {
    return r.AddConv2D() == kTfLiteOk && r.AddDepthwiseConv2D() == kTfLiteOk &&
           r.AddMaxPool2D() == kTfLiteOk && r.AddAveragePool2D() == kTfLiteOk &&
           r.AddFullyConnected() == kTfLiteOk && r.AddReshape() == kTfLiteOk &&
           r.AddAdd() == kTfLiteOk && r.AddMean() == kTfLiteOk &&
           r.AddShape() == kTfLiteOk && r.AddStridedSlice() == kTfLiteOk &&
           r.AddPack() == kTfLiteOk;
}

inline double Us(uint64_t cycles) { return (double)cycles / kCyclesPerUs; }

void Evaluate(const ModelInfo &info, ModelResult &res) {
    const tflite::Model *model = tflite::GetModel(info.data);
    if (model->version() != TFLITE_SCHEMA_VERSION) return;

    uint8_t *arena = (uint8_t *)heap_caps_aligned_alloc(
        16, kArenaSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!arena) arena = (uint8_t *)heap_caps_aligned_alloc(16, kArenaSize, MALLOC_CAP_SPIRAM);
    if (!arena) return;

    {
        OpResolver resolver;
        if (RegisterOps(resolver)) {
            g_profiler.Reset();
            tflite::MicroInterpreter interp(model, resolver, arena, kArenaSize, nullptr,
                                            &g_profiler);
            if (interp.AllocateTensors() == kTfLiteOk) {
                res.arena_used = interp.arena_used_bytes();
                TfLiteTensor *in = interp.input(0);
                TfLiteTensor *out = interp.output(0);
                const float inv_scale = 1.0f / (255.0f * in->params.scale);
                const int zp = in->params.zero_point;
                const int n_out = out->bytes;

                // Warm-up so the first (cold) invoke does not skew min/max.
                interp.Invoke();
                g_profiler.Reset();

                bool ok = true;
                for (int c = 0; ok && c < kClasses; c++) {
                    for (int k = 0; ok && k < kPerClass; k++) {
                        const unsigned char *px = kImages[c][k];

                        uint32_t t0 = esp_cpu_get_cycle_count();
                        for (int i = 0; i < kPixels; i++) {
                            int q = (int)lroundf(px[i] * inv_scale) + zp;
                            in->data.int8[i] = (int8_t)(q < -128 ? -128 : (q > 127 ? 127 : q));
                        }
                        uint32_t t1 = esp_cpu_get_cycle_count();
                        g_profiler.StartInvoke();
                        ok = interp.Invoke() == kTfLiteOk;
                        int pred = 0;
                        for (int i = 1; i < n_out; i++)
                            if (out->data.int8[i] > out->data.int8[pred]) pred = i;
                        uint32_t t2 = esp_cpu_get_cycle_count();

                        uint32_t classify = t2 - t1;
                        res.classify_cycles += classify;
                        res.frame_cycles += t2 - t0;
                        if (classify < res.classify_min) res.classify_min = classify;
                        if (classify > res.classify_max) res.classify_max = classify;
                        res.confusion[c][pred]++;
                        if (pred == c) res.correct++;
                        res.total++;
                        if ((k & 15) == 15) vTaskDelay(1);  // let IDLE/watchdog run
                    }
                }
                res.ok = ok;
                res.layers = g_profiler.count();
                for (int i = 0; i < res.layers; i++) {
                    res.layer_tag[i] = g_profiler.tag(i);
                    res.layer_cycles[i] = g_profiler.cycles(i);
                }
            }
        }
    }
    heap_caps_free(arena);
}

void PrintConfusion(const ModelResult &r) {
    printf("Confusion matrix (row = true, col = predicted)\n");
    printf("| T\\P |");
    for (int c = 0; c < kClasses; c++) printf(" %4d |", c);
    printf("\n|-----|");
    for (int c = 0; c < kClasses; c++) printf("------|");
    printf("\n");
    for (int t = 0; t < kClasses; t++) {
        printf("| %3d |", t);
        for (int p = 0; p < kClasses; p++) printf(" %4d |", r.confusion[t][p]);
        printf("\n");
    }
}

void PrintLayers(const ModelResult &r) {
    uint64_t sum = 0;
    for (int i = 0; i < r.layers; i++) sum += r.layer_cycles[i];
    printf("Per-layer time (avg over %d frames)\n", r.total);
    printf("| %2s | %-16s | %9s | %5s |\n", "#", "op", "avg_us", "%");
    printf("|----|------------------|-----------|-------|\n");
    for (int i = 0; i < r.layers; i++) {
        printf("| %2d | %-16s | %9.1f | %5.1f |\n", i, r.layer_tag[i],
               Us(r.layer_cycles[i]) / r.total, 100.0 * r.layer_cycles[i] / (double)sum);
    }
}

}  // namespace

extern "C" void model_bench_run_all(void) {
    printf("Test set: %d classes x %d images, CPU %d MHz\n", kClasses, kPerClass,
           CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
    const size_t heap_start = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);

    for (int m = 0; m < kModelCount; m++) {
        printf("\n===== %s =====\n", kModels[m].name);
        Evaluate(kModels[m], g_results[m]);
        if (!g_results[m].ok) {
            printf("FAILED\n");
            continue;
        }
        PrintConfusion(g_results[m]);
        PrintLayers(g_results[m]);
    }

    printf("\n===== Summary =====\n");
    printf("| %-9s | %7s | %12s | %12s | %7s |\n", "model", "acc_%", "classify_us", "frame_us",
           "FPS");
    printf("|-----------|---------|--------------|--------------|---------|\n");
    for (int m = 0; m < kModelCount; m++) {
        const ModelResult &r = g_results[m];
        if (!r.ok) continue;
        double classify = Us(r.classify_cycles) / r.total;
        double frame = Us(r.frame_cycles) / r.total;
        printf("| %-9s | %7.2f | %12.1f | %12.1f | %7.2f |\n", kModels[m].name,
               100.0 * r.correct / r.total, classify, frame, 1e6 / frame);
    }
    printf("(classify = Invoke + argmax; frame = 8-bit image quantize + Invoke + argmax)\n");

    printf("\n===== Resources =====\n");
    printf("| %-9s | %9s | %9s | %12s | %12s |\n", "model", "flash_B", "arena_B", "cls_min_us",
           "cls_max_us");
    printf("|-----------|-----------|-----------|--------------|--------------|\n");
    for (int m = 0; m < kModelCount; m++) {
        const ModelResult &r = g_results[m];
        if (!r.ok) continue;
        printf("| %-9s | %9u | %9u | %12.1f | %12.1f |\n", kModels[m].name, kModels[m].len,
               (unsigned)r.arena_used, Us(r.classify_min), Us(r.classify_max));
    }
    printf("Test images in flash : %u B\n", (unsigned)(sizeof(test_class_0) * kClasses));
    printf("Tensor arena alloc   : %u B (internal SRAM, PSRAM fallback)\n", (unsigned)kArenaSize);
    printf("Internal heap free   : %u B at start, min since boot %u B\n", (unsigned)heap_start,
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    printf("Task stack min free  : %u B\n",
           (unsigned)(uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t)));
}
