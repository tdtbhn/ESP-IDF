# Debug notes: esp_nn_conv_esp32p4.c — "mọi ảnh đều ra cùng 1 class"

File liên quan: `managed_components/espressif__esp-nn/src/convolution/esp_nn_conv_esp32p4.c`

## Triệu chứng

- Model: water-meter digit OCR, input UINT8 `[1,32,32,1]`, output UINT8 `[1,20]` (20 class).
- Dùng `CONFIG_NN_ANSI_C` (kernel ANSI-C gốc) → phân loại đúng, mỗi ảnh ra class khác nhau
  (vd: 9, 5, 8, 8, 12), nhưng chậm (~987 ms/ảnh).
- Dùng bản PIE tự viết cho ESP32-P4 (file này) → **mọi ảnh đều ra cùng 1 class** (Class=5),
  raw output gần như hằng số qua các ảnh khác nhau, nhanh (~130-140 ms/ảnh).

→ Dấu hiệu: kết quả không phụ thuộc ảnh đầu vào ⇒ nghi ngờ có gì đó bị ghi đè/hỏng theo cách
**xác định** (deterministic), không phải lỗi ngẫu nhiên theo dữ liệu ảnh.

## Call chain

```
AI_Engine.cc: Op_Resolver.AddConv2D()
  → esp-tflite-micro kernels/esp_nn/conv.cc: esp_nn_conv_s8()
    → esp_nn_conv_s8_esp32p4()   (file này, dispatcher chọn 1 trong 5 path theo shape)
        ├─ esp_nn_conv_s8_1x1        (filter 1x1, pad 0, stride 1)
        ├─ esp_nn_conv_s8_padded     (pad 0, filter_wd*in_ch >= 16)
        ├─ esp_nn_conv_s8_im2col     (window_len = filter_wd*filter_ht*in_ch >= 16)
        ├─ esp_nn_conv_s8_tiled      (có pad, window_len < 16)  ← layer đầu (in_ch=1) rơi vào đây
        └─ esp_nn_conv_s8_opt        (fallback generic, không PIE)
```

## Bug #1 (ROOT CAUSE, đã sửa): scratch buffer bị tính thiếu cho path `tiled`

**Vị trí:** `esp_nn_get_conv_scratch_size_esp32p4()`, nhánh "Padded case" (~dòng 937-965, trước khi sửa).

**Vấn đề:** `esp_nn_conv_s8_tiled()` áp dụng *channel-padding* — khi `filter_wd * in_ch < 16`
(vd. layer đầu: `in_ch=1`, `filter_wd=3` → `3 < 16`), nó pad kênh lên
`eff_ch = roundup16(ceil(16/filter_wd))` (= 16 với ví dụ trên) rồi cấp `tile_buf` theo `eff_ch`
đó (dòng ~736-786 trong hàm `esp_nn_conv_s8_tiled`).

Nhưng hàm tính kích thước scratch (`esp_nn_get_conv_scratch_size_esp32p4`) lại tính
`full_input_size` bằng **`in_ch` thô** (không phải `eff_ch`), nên hầu như luôn thấy "nhỏ hơn
L1D_BUDGET" và rơi vào nhánh "Monolithic" — nhánh này cũng dùng `in_ch` thô, **không hề tính
tới việc channel bị pad lên 16x**.

Ví dụ cụ thể (in_ch=1, filter 3x3, pad=1, input 32x32, out_ch=8):

- Trước khi sửa: hàm trả về **≈ 2372 byte**
- Thực tế `esp_nn_conv_s8_tiled` cần: **≈ 20 224 byte**
- → thiếu ~18 KB → tràn buffer, ghi đè lên vùng nhớ liền kề trong tensor arena (weight/bias/tensor
  của layer khác) → **mỗi lần infer đều bị đè giống hệt nhau** (vì trọng số và layout bộ nhớ không
  đổi) → output luôn giống nhau bất kể ảnh đầu vào.

**Fix đã áp dụng:** bỏ nhánh "Monolithic" sai, luôn tính theo `eff_ch` (giống hệt logic thật
trong `esp_nn_conv_s8_tiled`):

```c
/* Padded case: esp_nn_conv_s8_tiled always handles this shape (it applies
 * channel-padding to `eff_ch` whenever filter_wd * in_ch < 16, then sizes
 * its tile buffer off that eff_ch, NOT the raw in_ch). Mirror that exactly
 * here instead of computing a separate "monolithic" size off raw in_ch,
 * which under-counts by up to ~16x once channel-padding kicks in. */
int padded_input_wd = input_wd + 2 * pad_wd;
int eff_ch = in_ch;
int filt_aligned = 0;
if (filter_wd * in_ch < 16) {
    eff_ch = ((16 + filter_wd - 1) / filter_wd + 15) & ~15;
    filt_aligned = filter_wd * filter_ht * eff_ch * out_ch;
}
int tile_row_bytes = padded_input_wd * eff_ch;
int budget_for_input = L1D_BUDGET - offset_acc_scratch - filt_aligned;
int tile_T = 1;
if (budget_for_input > 0 && filter_ht * tile_row_bytes <= budget_for_input) {
    tile_T = (budget_for_input - filter_ht * tile_row_bytes)
             / (stride_ht * tile_row_bytes) + 1;
    if (tile_T > (int)(output_dims->height)) tile_T = output_dims->height;
}
int tile_input_rows = (tile_T - 1) * stride_ht + filter_ht + 2 * pad_ht;
input_scratch = tile_input_rows * tile_row_bytes;
filter_scratch = filt_aligned;
return input_scratch + filter_scratch + align_buf_size + offset_acc_scratch;
```

**Trạng thái:** đã áp dụng vào file. Cần `idf.py fullclean` trước khi build lại (đổi
scratch size ảnh hưởng tới cấp phát tensor arena).

## Bug #2 (latent, đã sửa nhưng KHÔNG phải nguyên nhân chính): thiếu `"memory"` clobber trong asm

Các file khác trong `espressif__esp-nn` (relu, avg_pool, max_pool, depthwise_conv esp32p4, và
macro `ESP_NN_QACC_EXTRACT_S32` trong `common_functions.h`) đều có `"memory"` trong clobber-list
của `asm volatile`. Nhưng `esp_nn_conv_esp32p4.c` thì không có ở đâu cả — có khả năng do các hàm
mới (`pie_dot_s8`, `conv_1x1_batch16`, `esp_nn_conv_s8_im2col`, `esp_nn_conv_s8_tiled`) được viết
thêm sau và không mang theo fix này.

Nguy cơ: các khối `asm volatile` đọc buffer (`im2col_buf`, `transposed[]`) mà code C vừa ghi ngay
trước đó, trong cùng 1 hàm (do `always_inline`/không phải call thật) — ở `-O2`, GCC có thể
reorder/loại bỏ store nếu không biết asm có đọc vùng nhớ đó.

**Đã thêm `"memory"` vào 5 chỗ:**

| # | Hàm                                                | Dòng (sau khi sửa) |
| - | --------------------------------------------------- | -------------------- |
| 1 | `pie_dot_s8()` nhánh `len>=32`                 | 102                  |
| 2 | `pie_dot_s8()` nhánh `len>=16`                 | 125                  |
| 3 | `conv_1x1_batch16()`                              | 190                  |
| 4 | `esp_nn_conv_s8_1x1()` nhánh `in_channels>=16` | 356                  |
| 5 | `esp_nn_conv_s8_padded()`                         | 497                  |

**Lưu ý:** sau khi thêm 5 chỗ này, output KHÔNG đổi (giống hệt cả số lẫn thời gian chạy so với
trước khi sửa) → xác nhận đây không phải nguyên nhân của triệu chứng "all-class-5", nhưng vẫn là
bug hợp lệ nên giữ fix lại (phòng ngừa compiler version khác/thay đổi code xung quanh sau này).

## Nếu build lại vẫn còn lỗi (sau khi sửa Bug #1)

Kế hoạch bisect (chưa cần làm nếu Bug #1 fix hết lỗi):

1. Tạm ép `esp_nn_conv_s8_esp32p4()` luôn gọi `esp_nn_conv_s8_opt()` (fallback generic không
   PIE) cho mọi layer, build + chạy thử.
2. Nếu kết quả về đúng như ANSI → bug nằm trong 1 (hoặc nhiều) trong 4 path PIE tự viết
   (`esp_nn_conv_s8_1x1`, `esp_nn_conv_s8_padded`, `esp_nn_conv_s8_im2col`,
   `esp_nn_conv_s8_tiled`).
3. Bật lại từng path một để khoanh vùng chính xác path nào hỏng, rồi soát riêng logic PIE
   (thứ tự MAC, offset requantize, lane format của QACC extract...) của path đó.

## Ghi chú khác

- Model input `[1,32,32,1]` UINT8 (scale 1/255, zp 0), output `[1,20]` UINT8 (scale 1/256, zp 0).
  Label mapping: class 0-9 = digit; class 10+d = kim đồng hồ đang lăn giữa d và d+1.
- File này chỉ có 1 commit git ("optimize", `d6c531ef`); phần lớn code (im2col, tiled,
  conv_1x1_batch16...) đang là **working-tree changes chưa commit** — cân nhắc commit sau khi
  xác nhận đã chạy đúng, để không mất lại công sức debug này.
