# Báo cáo mô hình trong `Model/`

Sinh bởi `Code/07_Deploy/Export_Deploy.ipynb`.

| | |
|---|---|
| Mô hình | YOLO11n, `04_Train_2class_clean/E1_clean`, 2 lớp (0 = good, 1 = defect) |
| Trọng số gốc | `Output/04_Train_2class_clean/E1_clean/weights/best.pt` |
| ONNX | `Output/06_ESPDL_Quantize/04_Train_2class_clean__E1_clean/coffee_E1_clean_320.onnx` |
| Chip | `esp32p4` |
| Lượng tử | esp-ppq 1.2.4, INT8, percentile + bias_correct, 256 ảnh calibration |
| File | `coffee_model.espdl` (3.29 MB), kèm test input/output để gọi `model->test()` |
| Hậu xử lý mặc định | score_thr 0.25, NMS IoU 0.7, top_k 100, tau 0.8 |

## Input / output

| tensor | shape_NHWC | dtype | exponent | scale |
|---|---|---|---|---|
| images | 1x320x320x3 | INT8 | -7 | 0.008 |
| box0 | 1x40x40x64 | INT8 | -3 | 0.125 |
| score0 | 1x40x40x2 | INT8 | -1 | 0.5 |
| box1 | 1x20x20x64 | INT8 | -3 | 0.125 |
| score1 | 1x20x20x2 | INT8 | -2 | 0.25 |
| box2 | 1x10x10x64 | INT8 | -4 | 0.062 |
| score2 | 1x10x10x2 | INT8 | -3 | 0.125 |

## Độ chính xác INT8 (mô phỏng esp-ppq, hậu xử lý giống firmware, ảnh resize bilinear)

Bộ Robusta đã che hạt chưa gán nhãn (`coffee_2class_v3_clean`). `tau` chọn trên val. Recall tính trên hạt có nhãn
(ghép box IoU >= 0.5, không phân biệt lớp); số hạt `good` rất ít nên recall good dao động mạnh.

| split | rule | mAP50 | mAP50_95 | R_good | R_defect | P_good | P_defect | balanced_recall | n_good | n_defect |
|---|---|---|---|---|---|---|---|---|---|---|
| val | argmax | 0.879 | 0.652 | 0.808 | 0.958 | 0.6 | 0.985 | 0.883 | 26 | 335 |
| val | tau=0.8 | 0.879 | 0.652 | 1.0 | 0.91 | 0.464 | 1.0 | 0.955 | 26 | 335 |
| test | argmax | 0.835 | 0.647 | 0.615 | 0.989 | 0.8 | 0.958 | 0.802 | 13 | 183 |
| test | tau=0.8 | 0.835 | 0.647 | 0.692 | 0.973 | 0.643 | 0.962 | 0.832 | 13 | 183 |

## Ảnh test trong `Data/c_arrays`

| stem | file | rgb888 | original | border | labels | expected |
|---|---|---|---|---|---|---|
| test_0 | _MG_1629_jpg.rf.18a8dc4f6bb16acc34aac565149dcb00.jpg | 213x320 | 426x640 | left 53, top 0 | 6 | 6 |
| test_1 | _MG_1446_jpg.rf.dcb27af34f7406c7577b18229f20dff8.jpg | 320x213 | 640x426 | left 0, top 53 | 4 | 4 |
| test_2 | _MG_1636_jpg.rf.b1e9b300a084fefb748a4536af9557f3.jpg | 213x320 | 426x640 | left 53, top 0 | 4 | 4 |
| test_3 | _MG_1340_jpg.rf.cbcd5ab3ff82215bdbb0ee57bda40603.jpg | 213x320 | 426x640 | left 53, top 0 | 6 | 7 |
