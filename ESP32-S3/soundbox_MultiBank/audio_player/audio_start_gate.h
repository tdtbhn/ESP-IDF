#pragma once

#include "audio_element.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Tang xu ly PCM dat giua decoder va softgain. Lam ba viec, tat ca deu tren cung
 * mot task nen khong ton them ring buffer / stack nhu khi ghep them element roi:
 *
 *   1. Fade-in dau luong  : lam mem `fade_ms` dau tien de PA vua bat khong "bup".
 *   2. Nen khoang lang    : cat bot cac doan lang dai nam GIUA cac tu.
 *   3. Doi toc do doc     : nhanh/cham hon ma GIU NGUYEN cao do giong (WSOLA).
 *
 * Muc 2 va 3 mac dinh tat. Phai goi cac ham set_* BEN DUOI truoc khi
 * audio_pipeline_run(), vi chung chi duoc doc mot lan trong open().
 *
 * Element stream nhu moi element thuong (khong block, khong giu, khong bat tay
 * release) nen khong bao gio treo hay quay vong task cua pipeline.
 */
audio_element_handle_t audio_start_gate_init(int sample_rate,
                                             int channels,
                                             int fade_ms);

/**
 * @brief Nen cac doan lang trong luong PCM.
 *
 * Cac file voice duoc TTS render san thuong co khoang lang dem o dau/cuoi va
 * giua cac ve cau. Khi ghep nhieu file lai (r.mp3 + so tien + don vi) nhung
 * khoang do cong don lai nghe rat le the. Ham nay cat moi doan lang dai hon
 * `keep_ms` xuong con dung `keep_ms`.
 *
 * Cat tren PCM chu khong phai tren khung MP3: khung "lang" cua MP3 van chua o
 * (slot) ma khung sau no tro nguoc ve qua main_data_begin, bo khung di se lam
 * hong bo giai ma. Tren PCM thi khong co rang buoc do.
 *
 * Diem cat luon nam giua hai mau deu co bien do <= threshold nen khong tao ra
 * tieng "tach".
 *
 * @param self       element tra ve boi audio_start_gate_init()
 * @param keep_ms    do dai lang toi da duoc giu lai (ms). <= 0 la tat tinh nang.
 * @param threshold  bien do (0..32767) coi la lang. 256 ~ -42 dBFS.
 */
esp_err_t audio_start_gate_set_squeeze(audio_element_handle_t self,
                                       int keep_ms,
                                       int threshold);

/**
 * @brief Doi toc do doc, giu nguyen cao do giong.
 *
 * Dung WSOLA (thu vien esp_sonic cua ADF) chu khong phai doi sample rate, nen
 * giong khong bi "the the". Khi speed = 1.0 thi khong tao gi ca - khong ton
 * them RAM/CPU.
 *
 * Khac voi element `sonic` co san cua ADF, ban nay CO xa bo dem noi bo khi het
 * luong (esp_sonic_flush_stream), nen khong bi cut mat am cuoi cung ("dong").
 *
 * @param self   element tra ve boi audio_start_gate_init()
 * @param speed  1.0 = nguyen ban; 1.2 = nhanh hon 20%. Hop le trong [0.5, 2.0].
 */
esp_err_t audio_start_gate_set_speed(audio_element_handle_t self, float speed);

#ifdef __cplusplus
}
#endif
