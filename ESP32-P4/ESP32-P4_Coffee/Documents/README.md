# Triển khai mô hình phát hiện hạt cà phê lỗi trên ESP32-P4

Mô hình YOLO11n (input 320×320, 2 lớp `good` / `defect`) đã lượng tử INT8 cho ESP-DL. Tài liệu này mô tả:
tiền xử lý input, input/output của mô hình, hậu xử lý, cách build và kiểm tra trên PC và trên chip.

Số liệu riêng của mô hình đang đóng gói (exponent, `tau`, độ chính xác) nằm trong [model_report.md](model_report.md).

## 1. Cấu trúc thư mục

```
Deploy/
├── Model/                      mô hình
│   ├── coffee_model.espdl      file nạp lên chip (FlatBuffers, INT8, kèm cặp input/output mẫu cho model->test())
│   ├── coffee_model.info       mô tả đồ thị + exponent từng tensor (chỉ để đọc)
│   └── coffee_model.json       cấu hình lượng tử (chỉ để đọc)
├── Data/
│   ├── c_arrays/               ảnh test dạng mảng C
│   │   ├── coffee_test_images.h/.c   bảng ảnh: kích thước, viền letterbox, nhãn, kết quả mong đợi
│   │   └── test_<k>.c                ảnh RGB888 + tensor input INT8 của ảnh thứ k
│   ├── ref_outputs/            input và 6 output INT8 thô của từng ảnh test (.bin) + expected.json
│   └── images/                 ảnh gốc, ảnh RGB888 dạng PNG, ảnh vẽ kết quả mong đợi
├── Incl/
│   ├── coffee_model_config.h   kích thước input, ngưỡng, tau, exponent (sinh tự động)
│   ├── coffee_preprocess.hpp   letterbox + lượng tử
│   └── coffee_postprocess.hpp  giải mã output, NMS, luật tau
├── Src/
│   ├── coffee_preprocess.cpp   C++ thuần, không phụ thuộc ESP-DL: dùng lại được trong firmware hoặc làm tham chiếu
│   └── coffee_postprocess.cpp
└── Documents/                  README.md (file này), model_report.md
```

`Model/`, `Data/`, `Incl/coffee_model_config.h` và `Documents/model_report.md` được sinh bởi
`Coffee/Code/07_Deploy/Export_Deploy.ipynb`. `Src/`, `Incl/coffee_pre/postprocess.hpp` và README là code/tài liệu viết tay.

## 2. Pipeline toàn trình

```
 Camera / ảnh                Tiền xử lý (ImagePreprocessor)            Mô hình (.espdl)           Hậu xử lý (coffee::postprocess)
┌──────────────┐   img_t    ┌──────────────────────────────┐  INT8   ┌─────────────────┐  6 x INT8  ┌───────────────────────────────┐
│ RGB888/RGB565│ ─────────► │ 1. letterbox về 320x320      │ ──────► │ YOLO11n         │ ─────────► │ 1. sigmoid score, lọc conf    │
│ W x H bất kỳ │            │    (giữ tỉ lệ, viền 114)      │ [1,320, │ backbone + neck │ box0/score0│ 2. giải mã box DFL            │
└──────────────┘            │ 2. pixel / 255               │  320,3] │ + head 6 output │ box1/score1│ 3. NMS không phân biệt lớp    │
                            │ 3. lượng tử INT8 (exp -7)    │  NHWC   │                 │ box2/score2│ 4. luật tau -> good / defect  │
                            └──────────────────────────────┘         └─────────────────┘            │ 5. đổi tọa độ về ảnh gốc      │
                                                                                                    └───────────────────────────────┘
                                                                                                            │
                                                                       std::vector<coffee::Detection> ◄─────┘
                                                                       {x1, y1, x2, y2, score, p_good, p_defect, cls}
```

Khối tiền xử lý dùng `dl::image::ImagePreprocessor` của ESP-DL (hoặc `coffee::letterbox_quantize_rgb888`), khối hậu xử lý dùng `coffee::postprocess`.

## 3. Tiền xử lý input

Mô hình được huấn luyện với ảnh RGB letterbox 320×320 chia 255. Trên chip phải tái tạo **đúng** phép biến đổi đó.

| Bước | Quy tắc | Ghi chú |
|---|---|---|
| Thứ tự kênh | **RGB** | Không phải BGR. Nếu nguồn là BGR, tạo `ImagePreprocessor(..., rgb_swap = true)` |
| Letterbox | `scale = min(320 / W, 320 / H)`; phần ảnh `cw = (int)(scale * W)`, `ch = (int)(scale * H)`; viền `left = (320 - cw) / 2`, `top = (320 - ch) / 2`; vùng còn lại tô `(114, 114, 114)` | Ảnh 640×426 → nội dung 320×213, `top = 53`, `bottom = 54` |
| Thu phóng | ESP-DL dùng **nearest neighbor**; Ultralytics lúc train dùng bilinear | Xem lưu ý cuối mục |
| Chuẩn hóa | `x = pixel / 255` (mean 0, std 255) | |
| Lượng tử | `q = clamp(round(x * 2^(-exp_in)), -128, 127)`, với `exp_in = -7`: `q = round(pixel * 128 / 255)` | pixel 0 → 0, 114 → 57, 128 → 64, 255 → 127 (bị kẹp) |
| Layout | Tensor INT8 `[1, 320, 320, 3]`, **NHWC**: phần tử `(y, x, c)` nằm ở `input[(y * 320 + x) * 3 + c]` | ONNX là NCHW, nhưng ESP-DL dùng NHWC |

Với ESP-DL, cả bảng trên chỉ là vài dòng (đúng như `coffee_detect.cpp` của ESP-DL):

```cpp
auto *pre = new dl::image::ImagePreprocessor(model, {0, 0, 0}, {255, 255, 255});   // mean, std (thang 0..255)
pre->enable_letterbox({114, 114, 114});
pre->preprocess(img);   // ghi thẳng vào tensor input của mô hình
```

`img` là `dl::image::img_t`:

```cpp
dl::image::img_t img = {.data = frame_buf, .width = 640, .height = 480,
                        .pix_type = dl::image::DL_IMAGE_PIX_TYPE_RGB565LE};   // hoặc RGB888, RGB565BE, ...
```

- **Camera của ESP32-P4** (MIPI-CSI + ISP, qua `esp_video` / `esp_cam_sensor`) thường cho RGB565 hoặc RGB888. Đặt đúng `pix_type` (để ý thứ tự byte của RGB565: LE hay BE).
  ImagePreprocessor tự đổi sang RGB888 trong lúc letterbox.
- **Ảnh JPEG** phải giải nén trước, ví dụ bằng bộ giải mã JPEG phần cứng của ESP32-P4 (`esp_driver_jpeg`) hoặc `dl::image::sw_decode_jpeg`.
- **Nearest neighbor và bilinear:** phép thu phóng nearest neighbor làm ảnh hơi răng cưa so với lúc train (bilinear), nên độ chính xác có thể giảm nhẹ.
  Nên cấu hình camera ra độ phân giải gần 320 ở cạnh dài, hoặc thu nhỏ trước bằng PPA (bộ xử lý ảnh 2D phần cứng của P4) rồi mới đưa vào ImagePreprocessor.
  Khi cạnh dài của ảnh đúng bằng 320, ImagePreprocessor không thu phóng mà chỉ thêm viền. Các ảnh test trong `Data/` dùng cách này.

Hàm `coffee::letterbox_quantize_rgb888()` (`Incl/coffee_preprocess.hpp`) làm cùng việc bằng C++ thuần (thu phóng nearest neighbor),
dùng khi không dùng ImagePreprocessor hoặc để đối chiếu.

## 4. Input / output của mô hình

| Tensor | Shape (NHWC) | Kiểu | Exponent | Ý nghĩa |
|---|---|---|---|---|
| `images` | 1×320×320×3 | INT8 | −7 | ảnh RGB letterbox / 255 |
| `box0` | 1×40×40×64 | INT8 | −3 | stride 8: 64 = 4 cạnh × 16 bin DFL |
| `score0` | 1×40×40×2 | INT8 | −1 | stride 8: logit [good, defect] |
| `box1` | 1×20×20×64 | INT8 | −3 | stride 16 |
| `score1` | 1×20×20×2 | INT8 | −2 | stride 16 |
| `box2` | 1×10×10×64 | INT8 | −4 | stride 32 |
| `score2` | 1×10×10×2 | INT8 | −3 | stride 32 |

Exponent trên là của bản ESP32-P4 hiện tại; esp-ppq chọn lại mỗi lần lượng tử, nên chúng **có thể đổi**. Firmware nên đọc exponent trực tiếp từ tensor
(`(int)tensor->exponent`) thay vì hard-code. Giá trị của bản hiện tại ở `model_report.md` và `Incl/coffee_model_config.h`.

- Giá trị thực của một phần tử = `int8 × 2^exponent`.
- Ô lưới `(y, x)` của head `i` (stride `s` = 8, 16, 32; kích thước `G` = 40, 20, 10):
  - `score[(y * G + x) * 2 + c]`: `c = 0` là good, `c = 1` là defect. Đây là logit, xác suất = `sigmoid(logit)`.
    Hai lớp độc lập (sigmoid, không phải softmax), nên `p_good + p_defect` không nhất thiết bằng 1.
  - `box[(y * G + x) * 64 + side * 16 + bin]`: `side` 0..3 = trái, trên, phải, dưới.
- Lấy output theo tên: `model->get_output("box0")`, … (tên do `export_onnx.py` của ESP-DL đặt; `yolo11PostProcessor` của ESP-DL cũng tìm theo các tên này).

## 5. Hậu xử lý (`Src/coffee_postprocess.cpp`)

```
với mỗi head i (stride s), mỗi ô (y, x):
    p_good   = sigmoid(score[y, x, 0] * 2^exp_score)
    p_defect = sigmoid(score[y, x, 1] * 2^exp_score)
    conf = max(p_good, p_defect);  bỏ ô nếu conf < score_thr                    (mặc định 0.25)
    với mỗi cạnh k ∈ {trái, trên, phải, dưới}:
        d_k = Σ_{j=0..15} j * softmax(box[y, x, 16k .. 16k+15] * 2^exp_box)_j  (đơn vị: ô lưới)
    x1 = (x + 0.5 - d_trái) * s     y1 = (y + 0.5 - d_trên) * s
    x2 = (x + 0.5 + d_phải) * s     y2 = (y + 0.5 + d_dưới) * s                 (pixel trên ảnh 320x320)
sắp xếp ứng viên theo conf giảm dần
NMS không phân biệt lớp: bỏ box có IoU > nms_thr (0.7) với box đã giữ; giữ tối đa top_k (100) box
với mỗi box giữ lại:
    cls = defect nếu p_defect / (p_good + p_defect) >= tau, ngược lại good   (tau <= 0: lớp có p lớn hơn)
    x_gốc = (x - border_left) * inv_scale_x,  y_gốc = (y - border_top) * inv_scale_y, kẹp trong ảnh
```

- **Tại sao không dùng `dl::detect::yolo11PostProcessor` của ESP-DL?** Bộ đó chọn lớp theo argmax và tạo một ứng viên cho mỗi lớp vượt ngưỡng.
  Dữ liệu train có ~93% hạt lỗi, nên argmax làm recall của hạt `good` thấp. Luật `tau` (chọn trên tập val) cân bằng lại recall hai lớp.
  Các phần còn lại (sigmoid, DFL, `stride/2` offset, NMS không phân biệt lớp) giống hệt ESP-DL.
- **`tau`**: tăng `tau` thì ít báo nhầm hạt tốt thành lỗi hơn nhưng bỏ sót hạt lỗi nhiều hơn. Đổi trong `PostprocessParams::tau` (mặc định `COFFEE_TAU` trong `coffee_model_config.h`).
- **`top_k`**: ví dụ `coco_detect` của ESP-DL đặt 10; một khay cà phê có thể có nhiều hạt hơn, nên đặt 100.
- **Thời gian**: phần lớn ô lưới bị loại ngay ở bước so ngưỡng trên logit nguyên (không cần tính sigmoid), nên hậu xử lý chỉ tốn rất ít so với mô hình.

## 6. Ghép các khối với ESP-DL (gợi ý)

```cpp
#include "coffee_model_config.h"
#include "coffee_postprocess.hpp"
#include "dl_image_preprocessor.hpp"
#include "dl_model_base.hpp"

extern const uint8_t coffee_model_espdl[] asm("_binary_coffee_model_espdl_start");   // nhúng bằng target_add_aligned_binary_data

// Khởi tạo một lần
dl::Model *model = new dl::Model((const char *)coffee_model_espdl, fbs::MODEL_LOCATION_IN_FLASH_RODATA);
// model->test();      // tùy chọn: so với cặp input/output mẫu trong .espdl, gọi TRƯỚC minimize()
model->minimize();
auto *pre = new dl::image::ImagePreprocessor(model, {0, 0, 0}, {255, 255, 255});
pre->enable_letterbox({COFFEE_PAD_VALUE, COFFEE_PAD_VALUE, COFFEE_PAD_VALUE});

coffee::HeadOutput heads[3];
const char *box_names[3] = {"box0", "box1", "box2"}, *score_names[3] = {"score0", "score1", "score2"};
for (int i = 0; i < 3; i++) {
    dl::TensorBase *b = model->get_output(box_names[i]), *s = model->get_output(score_names[i]);
    heads[i] = {(const int8_t *)b->data, (const int8_t *)s->data, s->shape[1], s->shape[2],
                (int)b->exponent, (int)s->exponent, COFFEE_INPUT_H / s->shape[1]};
}

// Mỗi frame
dl::image::img_t img = {.data = frame, .width = w, .height = h, .pix_type = dl::image::DL_IMAGE_PIX_TYPE_RGB565LE};
pre->preprocess(img);
model->run();

coffee::Letterbox lb;
lb.inv_scale_x = pre->get_resize_scale_x(true);
lb.inv_scale_y = pre->get_resize_scale_y(true);
lb.border_left = pre->get_border_left();
lb.border_top = pre->get_border_top();
lb.src_w = w;
lb.src_h = h;
std::vector<coffee::Detection> dets;
coffee::postprocess(heads, lb, coffee::default_params(), dets);
```

- Con trỏ `data` của output không đổi giữa các lần `run()`, nên `heads` chỉ cần tạo một lần.
- Muốn bỏ qua ImagePreprocessor (ví dụ dùng ảnh test `coffee_test_<k>_input`): `memcpy(model->get_input()->data, input, 320 * 320 * 3)`,
  rồi đặt `lb.border_left/top` theo `coffee_test_images[k]`, `inv_scale = 1`, `src_w/h = width/height` của ảnh.
- Mô hình có thể đặt ở flash rodata (nhúng vào app), partition riêng (`MODEL_LOCATION_IN_FLASH_PARTITION`) hoặc thẻ SD
  (`MODEL_LOCATION_IN_SDCARD`). Mặc định ESP-DL chép trọng số sang PSRAM (`param_copy = true`), nên cần bật PSRAM.
  Cấu hình `sdkconfig` cho P4 có thể lấy từ `examples/tutorial` của ESP-DL (`sdkconfig.defaults.esp32p4`).
- Kết quả mong đợi trong `Data/` là mô phỏng INT8 của esp-ppq trên PC. Kernel INT8 trên chip có thể làm tròn khác ở vài lớp,
  nên khi so trên chip hãy dùng dung sai (ví dụ box ±3 px, xác suất ±0.08) thay vì so bằng tuyệt đối.

## 7. Dữ liệu test

Lấy từ split **test** của bộ Robusta (`coffee_2class_v3_clean`), ưu tiên ảnh có hạt `good` (lớp hiếm) và có một ảnh dọc.
Ảnh gốc 640×426 được thu nhỏ bằng đúng phép resize của Ultralytics thành 320×213 (hoặc 213×320). Danh sách ảnh ở `model_report.md`,
ảnh vẽ kết quả mong đợi ở `Data/images/test_<k>_expected.jpg` (đỏ = defect, xanh = good, trắng = nhãn).

| Mảng trong `test_<k>.c` | Kích thước | Dùng với |
|---|---|---|
| `coffee_test_<k>_rgb888` | `width × height × 3` byte, R G B, theo hàng | `img_t` với pix_type RGB888 → ImagePreprocessor |
| `coffee_test_<k>_input` | `320 × 320 × 3` int8, NHWC | chép thẳng vào tensor input (bỏ qua tiền xử lý) |

`coffee_test_images[k]` (`coffee_test_images.h`) chứa kích thước, viền letterbox, nhãn (`gt`) và kết quả mong đợi (`expected`).
Tọa độ tính theo pixel của ảnh RGB888.

Muốn xuất ảnh khác hoặc nhiều ảnh hơn: đặt `N_TEST` rồi chạy lại notebook. Mỗi ảnh chiếm khoảng 0.5 MB flash (mảng RGB888 + mảng INT8).

## 8. Sinh lại gói (mô hình khác, chip khác)

```bash
cd Coffee/Code/07_Deploy
EXPERIMENT=04_Train_2class_clean RUN=E1_clean TARGET=esp32p4 N_TEST=4 \
  jupyter nbconvert --to notebook --execute Export_Deploy.ipynb --output-dir ../../Output/07_Deploy/<tên>
```

- Cần chạy `06_ESPDL_Quantize/01_Export_ONNX.ipynb` trước để có file ONNX (export theo đúng cách của ESP-DL).
- `TARGET=esp32s3`: lượng tử cho ESP32-S3, **Mô hình P4 không chạy trên S3 và ngược lại.**
- Notebook ghi đè `Model/`, `Data/`, `Incl/coffee_model_config.h`, `Documents/model_report.md` và tạo
  `Coffee/Output/07_Deploy/<EXPERIMENT>__<RUN>/Deploy.zip`.
- TQT (tinh chỉnh lượng tử của ESP-DL) cần esp-ppq ≥ 1.2.7. Notebook tự bật TQT khi esp-ppq hỗ trợ.

## 9. Lưu ý

- Gói này **chưa được chạy trên chip**. Kết quả mong đợi đến từ mô phỏng esp-ppq trên PC.
- Độ chính xác trong `model_report.md` đo trên ảnh chụp của bộ dữ liệu Roboflow (nền, ánh sáng, độ phân giải khác camera của bạn).
  Tập test chỉ có rất ít hạt `good`. Cần thu ảnh bằng chính camera trên MCU để đánh giá lại và chỉnh `tau`.
- Mô hình chỉ thấy một mặt của hạt; để phân loại theo tiêu chuẩn cần chụp cả hai mặt hoặc lật hạt.
