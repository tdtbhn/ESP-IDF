// Guard around the esp-nn RISC-V PIE conv kernels (linked in with -Wl,--wrap, see CMakeLists.txt).
//
// esp-nn 1.3.1 PIE conv gives wrong results for some layer shapes (alexnet collapses to a single
// class) and faults in the 1x1 path (mobilenet). For every distinct layer shape this wrapper runs
// the PIE kernel and the reference ANSI kernel on the first few calls, compares them, and from then
// on uses PIE only for shapes that matched. Mismatching shapes are printed once ("PIE-GUARD").
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_nn_ansi_headers.h"
#include "esp_nn_defs.h"

// Set to 1 to send 1x1 stride-1 convs with >= 16 input channels straight to ANSI. They faulted in
// the original mobilenet run, but that run also had the scratch overflow fixed below, which may have
// been the real cause, so this is off by default: the first calls are compared against ANSI instead.
#define PIE_GUARD_SKIP_1X1_WIDE 0
#define PIE_GUARD_CHECKS        2   // calls compared per shape before the verdict is trusted
#define PIE_GUARD_MAX_SHAPES    48

void __real_esp_nn_conv_s8_riscv_pie(const data_dims_t *, const int8_t *, const data_dims_t *,
                                     const int8_t *, const int32_t *, const data_dims_t *, int8_t *,
                                     const conv_params_t *, const quant_data_t *);
void __real_esp_nn_depthwise_conv_s8_riscv_pie(const data_dims_t *, const int8_t *,
                                               const data_dims_t *, const int8_t *, const int32_t *,
                                               const data_dims_t *, int8_t *,
                                               const dw_conv_params_t *, const quant_data_t *);

int __real_esp_nn_get_conv_scratch_size_riscv_pie(const data_dims_t *, const data_dims_t *,
                                                  const data_dims_t *, const conv_params_t *);

// esp-nn 1.3.1 sizes the scratch buffer of the "tiled" conv path (padding != 0, filter_wd * in_ch
// < 16, e.g. a 3x3 pad-1 first layer with 1 input channel) from the raw in_ch, but
// esp_nn_conv_s8_tiled() pads the channels up to 16 and copies the input into the tile buffer with
// that stride. The buffer is ~15x too small, so the conv writes over the neighbouring tensors in the
// arena. This mirrors esp_nn_conv_s8_tiled()'s real requirement and takes the larger of the two.
#define PIE_L1D_BUDGET 32768

int __wrap_esp_nn_get_conv_scratch_size_riscv_pie(const data_dims_t *in, const data_dims_t *f,
                                                  const data_dims_t *out, const conv_params_t *p) {
    const int base = __real_esp_nn_get_conv_scratch_size_riscv_pie(in, f, out, p);

    const int is_1x1 = f->width == 1 && f->height == 1 && p->stride.width == 1 &&
                       p->stride.height == 1 && p->padding.width == 0 && p->padding.height == 0;
    const int padded_direct = p->padding.width == 0 && p->padding.height == 0 &&
                              f->width * in->channels >= 16;
    const int im2col = f->width * f->height * in->channels >= 16;
    const int is_tiled = !is_1x1 && !padded_direct && !im2col &&
                         (p->padding.width != 0 || p->padding.height != 0);
    if (!is_tiled) return base;

    const int filter_sum_size = out->channels * 4;
    int eff_ch = in->channels;
    int aligned_filter = 0;
    if (f->width * in->channels < 16) {
        eff_ch = (((16 + f->width - 1) / f->width) + 15) & ~15;
        aligned_filter = f->width * f->height * eff_ch * out->channels;
    }
    const int padded_wd = in->width + 2 * p->padding.width;
    const int row_bytes = padded_wd * eff_ch;
    const int used = filter_sum_size + aligned_filter;
    int tile_t = out->height;
    if (row_bytes * (in->height + 2 * p->padding.height) + used > PIE_L1D_BUDGET) {
        const int budget = PIE_L1D_BUDGET - used;
        if (f->height * row_bytes <= budget) {
            tile_t = (budget - f->height * row_bytes) / (p->stride.height * row_bytes) + 1;
            if (tile_t < 1) tile_t = 1;
            if (tile_t > out->height) tile_t = out->height;
        }
    }
    const int tile_rows = (tile_t - 1) * p->stride.height + f->height;
    const int need = used + tile_rows * row_bytes + 32 /* alignment */ + filter_sum_size /* margin */;
    return need > base ? need : base;
}

typedef struct {
    uint32_t key;
    uint8_t checks;
    uint8_t bad;
} shape_state_t;

static shape_state_t s_shapes[PIE_GUARD_MAX_SHAPES];
static int s_nshapes;

static uint32_t make_key(int dw, const data_dims_t *in, const data_dims_t *f, const data_dims_t *out,
                         int sw, int sh, int pw, int ph) {
    uint32_t h = dw ? 2166136261u : 16777619u;
    const int32_t v[] = {in->width, in->height, in->channels, f->width, f->height,
                         out->channels, sw, sh, pw, ph};
    for (unsigned i = 0; i < sizeof(v) / sizeof(v[0]); i++) h = (h ^ (uint32_t)v[i]) * 16777619u;
    return h;
}

static shape_state_t *find_shape(uint32_t key) {
    for (int i = 0; i < s_nshapes; i++)
        if (s_shapes[i].key == key) return &s_shapes[i];
    if (s_nshapes >= PIE_GUARD_MAX_SHAPES) return NULL;
    shape_state_t *s = &s_shapes[s_nshapes++];
    s->key = key;
    s->checks = 0;
    s->bad = 0;
    return s;
}

// Returns number of mismatching bytes; *max_diff gets the largest |pie - ref|.
static size_t compare(const int8_t *a, const int8_t *b, size_t n, int *max_diff) {
    size_t bad = 0;
    int md = 0;
    for (size_t i = 0; i < n; i++) {
        int d = (int)a[i] - (int)b[i];
        if (d < 0) d = -d;
        if (d) bad++;
        if (d > md) md = d;
    }
    *max_diff = md;
    return bad;
}

void __wrap_esp_nn_conv_s8_riscv_pie(const data_dims_t *in, const int8_t *in_data,
                                     const data_dims_t *f, const int8_t *f_data, const int32_t *bias,
                                     const data_dims_t *out, int8_t *out_data,
                                     const conv_params_t *p, const quant_data_t *q) {
    const size_t n = (size_t)out->width * out->height * out->channels;
    const int is_1x1 = f->width == 1 && f->height == 1 && p->stride.width == 1 &&
                       p->stride.height == 1 && p->padding.width == 0 && p->padding.height == 0;

    if (PIE_GUARD_SKIP_1X1_WIDE && is_1x1 && in->channels >= 16) {
        esp_nn_conv_s8_ansi(in, in_data, f, f_data, bias, out, out_data, p, q);
        return;
    }

    shape_state_t *s = find_shape(make_key(0, in, f, out, p->stride.width, p->stride.height,
                                           p->padding.width, p->padding.height));
    if (s && s->bad) {
        esp_nn_conv_s8_ansi(in, in_data, f, f_data, bias, out, out_data, p, q);
        return;
    }
    if (!s || s->checks >= PIE_GUARD_CHECKS) {
        __real_esp_nn_conv_s8_riscv_pie(in, in_data, f, f_data, bias, out, out_data, p, q);
        return;
    }

    int8_t *ref = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    __real_esp_nn_conv_s8_riscv_pie(in, in_data, f, f_data, bias, out, out_data, p, q);
    if (!ref) return;
    esp_nn_conv_s8_ansi(in, in_data, f, f_data, bias, out, ref, p, q);
    int md;
    size_t bad = compare(out_data, ref, n, &md);
    s->checks++;
    if (bad) {
        s->bad = 1;
        printf("PIE-GUARD conv  MISMATCH in %dx%dx%d f %dx%d out_c %d stride %dx%d pad %dx%d: "
               "%u/%u bytes differ, max diff %d -> using ANSI\n",
               (int)in->width, (int)in->height, (int)in->channels, (int)f->width, (int)f->height,
               (int)out->channels, (int)p->stride.width, (int)p->stride.height,
               (int)p->padding.width, (int)p->padding.height, (unsigned)bad, (unsigned)n, md);
        memcpy(out_data, ref, n);
    } else if (s->checks == PIE_GUARD_CHECKS) {
        printf("PIE-GUARD conv  ok       in %dx%dx%d f %dx%d out_c %d stride %dx%d pad %dx%d\n",
               (int)in->width, (int)in->height, (int)in->channels, (int)f->width, (int)f->height,
               (int)out->channels, (int)p->stride.width, (int)p->stride.height,
               (int)p->padding.width, (int)p->padding.height);
    }
    heap_caps_free(ref);
}

void __wrap_esp_nn_depthwise_conv_s8_riscv_pie(const data_dims_t *in, const int8_t *in_data,
                                               const data_dims_t *f, const int8_t *f_data,
                                               const int32_t *bias, const data_dims_t *out,
                                               int8_t *out_data, const dw_conv_params_t *p,
                                               const quant_data_t *q) {
    const size_t n = (size_t)out->width * out->height * out->channels;
    shape_state_t *s = find_shape(make_key(1, in, f, out, p->stride.width, p->stride.height,
                                           p->padding.width, p->padding.height));
    if (s && s->bad) {
        esp_nn_depthwise_conv_s8_ansi(in, in_data, f, f_data, bias, out, out_data, p, q);
        return;
    }
    if (!s || s->checks >= PIE_GUARD_CHECKS) {
        __real_esp_nn_depthwise_conv_s8_riscv_pie(in, in_data, f, f_data, bias, out, out_data, p, q);
        return;
    }

    int8_t *ref = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    __real_esp_nn_depthwise_conv_s8_riscv_pie(in, in_data, f, f_data, bias, out, out_data, p, q);
    if (!ref) return;
    esp_nn_depthwise_conv_s8_ansi(in, in_data, f, f_data, bias, out, ref, p, q);
    int md;
    size_t bad = compare(out_data, ref, n, &md);
    s->checks++;
    if (bad) {
        s->bad = 1;
        printf("PIE-GUARD dwconv MISMATCH in %dx%dx%d f %dx%d out_c %d stride %dx%d pad %dx%d: "
               "%u/%u bytes differ, max diff %d -> using ANSI\n",
               (int)in->width, (int)in->height, (int)in->channels, (int)f->width, (int)f->height,
               (int)out->channels, (int)p->stride.width, (int)p->stride.height,
               (int)p->padding.width, (int)p->padding.height, (unsigned)bad, (unsigned)n, md);
        memcpy(out_data, ref, n);
    } else if (s->checks == PIE_GUARD_CHECKS) {
        printf("PIE-GUARD dwconv ok      in %dx%dx%d f %dx%d out_c %d stride %dx%d pad %dx%d\n",
               (int)in->width, (int)in->height, (int)in->channels, (int)f->width, (int)f->height,
               (int)out->channels, (int)p->stride.width, (int)p->stride.height,
               (int)p->padding.width, (int)p->padding.height);
    }
    heap_caps_free(ref);
}
