#include "audio_start_gate.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_sonic.h"

static const char *TAG = "AUDIO_GATE";

#define AUDIO_START_GATE_BUFFER_SIZE  1024   /* 512 mau mono = 23 ms/lan process */
#define AUDIO_START_GATE_RB_SIZE      2048
/* Bo dem ra khi doi toc do: 512 short. Doc lai theo tung khoi nay cho den khi
 * WSOLA het du lieu, nen speed < 1.0 (dan dai ra) van khong tran. */
#define AUDIO_START_GATE_OUT_SHORTS    512

typedef struct {
    /* fade-in dau luong */
    uint32_t fade_total_samples;
    uint32_t fade_samples_done;

    int channels;
    int sample_rate;

    /* nen khoang lang */
    int squeeze_keep_frames;   /* 0 = tat */
    int squeeze_thresh;
    int squeeze_run;           /* so frame lang lien tiep dang dem */

    /* doi toc do (WSOLA) */
    float    speed;
    void    *sonic;            /* NULL = phat toc do goc */
    int16_t *outbuf;
    bool     flushed;
} audio_start_gate_t;

/* ---------------- fade-in ---------------- */

static void gate_fade(audio_start_gate_t *g, int16_t *samples, int sample_count)
{
    uint32_t fade_total = g->fade_total_samples;
    if (fade_total == 0 || g->fade_samples_done >= fade_total) {
        return;
    }

    uint32_t fade_done = g->fade_samples_done;
    int channels = g->channels;
    uint32_t total_frames = fade_total / (uint32_t)channels;

    for (int i = 0; i < sample_count && fade_done < fade_total; ++i) {
        /* Mot he so cho moi PCM frame de hai kenh khong lech nhau. */
        uint32_t frame = fade_done / (uint32_t)channels;
        int32_t gain_q15 = (int32_t)(((uint64_t)(frame + 1) * 32768U) /
                                     total_frames);
        samples[i] = (int16_t)(((int32_t)samples[i] * gain_q15) / 32768);
        ++fade_done;
    }
    g->fade_samples_done = fade_done;
}

/* ---------------- nen khoang lang ---------------- */

/*
 * Cat tai cho. Chi so ghi luon <= chi so doc nen khong bao gio de len du lieu
 * chua xu ly. Tra ve so mau con lai.
 */
static int gate_squeeze(audio_start_gate_t *g, int16_t *s, int sample_count)
{
    if (g->squeeze_keep_frames <= 0) {
        return sample_count;
    }

    int ch = g->channels;
    int frames = sample_count / ch;
    int w = 0;

    for (int f = 0; f < frames; ++f) {
        const int16_t *src = &s[f * ch];
        int peak = 0;
        for (int c = 0; c < ch; ++c) {
            int v = src[c] < 0 ? -(int)src[c] : (int)src[c];
            if (v > peak) {
                peak = v;
            }
        }

        if (peak <= g->squeeze_thresh) {
            /* Van giu `keep_frames` dau tien cua moi doan lang: nhip nghi giua
             * cac ve cau la co chu y, chi cat phan thua ra. */
            if (++g->squeeze_run > g->squeeze_keep_frames) {
                continue;
            }
        } else {
            g->squeeze_run = 0;
        }

        if (w != f) {
            memmove(&s[w * ch], src, (size_t)ch * sizeof(int16_t));
        }
        ++w;
    }

    return w * ch;
}

/* ---------------- vong doi element ---------------- */

static esp_err_t audio_start_gate_open(audio_element_handle_t self)
{
    /*
     * Bat buoc phai co open callback: audio_element_process_init() chi chuyen
     * element sang AEL_STATE_RUNNING khi open() tra ESP_OK. Thieu no thi element
     * ket o AEL_STATE_INIT, process() khong bao gio duoc goi, task quay vong
     * trong audio_element_task -> chet doi IDLE -> WDT.
     */
    audio_start_gate_t *g = audio_element_getdata(self);
    if (!g) {
        return ESP_FAIL;
    }

    g->fade_samples_done = 0;
    g->squeeze_run = 0;
    g->flushed = false;

    if (g->speed > 0.999f && g->speed < 1.001f) {
        return ESP_OK;   /* toc do goc: khong cap phat gi them */
    }

    g->outbuf = calloc(AUDIO_START_GATE_OUT_SHORTS, sizeof(int16_t));
    if (!g->outbuf) {
        ESP_LOGE(TAG, "Khong du RAM cho bo dem doi toc do, phat toc do goc");
        return ESP_OK;
    }

    g->sonic = esp_sonic_create_stream(g->sample_rate, g->channels);
    if (!g->sonic) {
        ESP_LOGE(TAG, "esp_sonic_create_stream that bai, phat toc do goc");
        free(g->outbuf);
        g->outbuf = NULL;
        return ESP_OK;
    }

    esp_sonic_set_resample_mode(g->sonic, 0);
    esp_sonic_set_speed(g->sonic, g->speed);
    esp_sonic_set_pitch(g->sonic, 1.0f);   /* giu nguyen cao do giong doc */
    esp_sonic_set_rate(g->sonic, 1.0f);
    esp_sonic_set_volume(g->sonic, 1.0f);
    esp_sonic_set_chord_pitch(g->sonic, 0);
    esp_sonic_set_quality(g->sonic, 0);
    ESP_LOGI(TAG, "Doc %.2fx (giu cao do), %d Hz %d ch", g->speed,
             g->sample_rate, g->channels);
    return ESP_OK;
}

static esp_err_t audio_start_gate_close(audio_element_handle_t self)
{
    audio_start_gate_t *g = audio_element_getdata(self);
    if (!g) {
        return ESP_OK;
    }
    if (g->sonic) {
        esp_sonic_destroy_stream(g->sonic);
        g->sonic = NULL;
    }
    if (g->outbuf) {
        free(g->outbuf);
        g->outbuf = NULL;
    }
    return ESP_OK;
}

/* Day mot khoi PCM da doi toc do ra downstream. */
static audio_element_err_t gate_drain_sonic(audio_element_handle_t self,
                                            audio_start_gate_t *g)
{
    audio_element_err_t last = AEL_IO_TIMEOUT;
    int frames;

    while ((frames = esp_sonic_read_from_stream(
                g->sonic, g->outbuf,
                AUDIO_START_GATE_OUT_SHORTS / g->channels)) > 0) {
        int out_samples = frames * g->channels;
        if (out_samples > AUDIO_START_GATE_OUT_SHORTS) {
            out_samples = AUDIO_START_GATE_OUT_SHORTS;
        }
        gate_fade(g, g->outbuf, out_samples);
        last = audio_element_output(self, (char *)g->outbuf,
                                    out_samples * (int)sizeof(int16_t));
        if (last <= 0) {
            break;
        }
    }
    return last;
}

static audio_element_err_t audio_start_gate_process(audio_element_handle_t self,
                                                    char *buffer,
                                                    int buffer_len)
{
    audio_start_gate_t *g = audio_element_getdata(self);
    if (!g) {
        return AEL_PROCESS_FAIL;
    }

    int read_len = audio_element_input(self, buffer, buffer_len);
    if (read_len <= 0) {
        /*
         * Het luong: WSOLA con giu lai mot cua so mau ben trong. Phai xa ra,
         * neu khong am cuoi cung ("dong") bi cut mat ~20-50 ms. Day dung la cho
         * element `sonic` co san cua ADF bo sot.
         */
        if (read_len == AEL_IO_DONE && g->sonic && !g->flushed) {
            g->flushed = true;
            esp_sonic_flush_stream(g->sonic);
            (void)gate_drain_sonic(self, g);
        }
        /* AEL_IO_DONE / AEL_IO_TIMEOUT tra ve nguyen ven; framework tu block
         * tren input rong theo input timeout nen khong bao gio quay vong. */
        return read_len;
    }

    int16_t *samples = (int16_t *)buffer;
    int sample_count = read_len / (int)sizeof(int16_t);

    sample_count = gate_squeeze(g, samples, sample_count);
    if (sample_count <= 0) {
        /*
         * Ca goi deu la lang thua va da bi cat het. KHONG duoc tra 0: trong
         * audio_element_process_running(), AEL_IO_OK (= 0) duoc xu ly y het
         * AEL_IO_DONE va se ket thuc element giua chung. AEL_IO_TIMEOUT la ma
         * duy nhat co nghia "lan nay khong ra gi, cu chay tiep".
         */
        return AEL_IO_TIMEOUT;
    }

    if (!g->sonic) {
        gate_fade(g, samples, sample_count);
        return audio_element_output(self, buffer,
                                    sample_count * (int)sizeof(int16_t));
    }

    esp_sonic_write_to_stream(g->sonic, samples, sample_count / g->channels);
    return gate_drain_sonic(self, g);
}

static esp_err_t audio_start_gate_destroy(audio_element_handle_t self)
{
    audio_start_gate_t *g = audio_element_getdata(self);
    if (g) {
        audio_start_gate_close(self);
        free(g);
    }
    return ESP_OK;
}

audio_element_handle_t audio_start_gate_init(int sample_rate,
                                             int channels,
                                             int fade_ms)
{
    if (sample_rate <= 0 || (channels != 1 && channels != 2) || fade_ms < 0) {
        return NULL;
    }

    audio_start_gate_t *gate = calloc(1, sizeof(*gate));
    if (!gate) {
        return NULL;
    }

    uint64_t fade_frames = ((uint64_t)sample_rate * (uint32_t)fade_ms) / 1000U;
    if (fade_ms > 0 && fade_frames == 0) {
        fade_frames = 1;
    }
    gate->channels = channels;
    gate->sample_rate = sample_rate;
    gate->fade_total_samples = (uint32_t)(fade_frames * (uint32_t)channels);
    gate->fade_samples_done = 0;
    gate->speed = 1.0f;

    audio_element_cfg_t cfg = DEFAULT_AUDIO_ELEMENT_CONFIG();
    cfg.open = audio_start_gate_open;
    cfg.close = audio_start_gate_close;
    cfg.process = audio_start_gate_process;
    cfg.destroy = audio_start_gate_destroy;
    cfg.buffer_len = AUDIO_START_GATE_BUFFER_SIZE;
    cfg.out_rb_size = AUDIO_START_GATE_RB_SIZE;
    /* WSOLA chay ngay trong task nay. Phai o core 1 cung src/dec/i2s: core 0 la
     * core cua Wi-Fi (CONFIG_ESP_WIFI_TASK_PINNED_TO_CORE_0), de o do vua bi
     * gianh CPU vua bat PCM di qua lai giua hai core moi buffer. */
    cfg.task_stack = 4096;
    cfg.task_prio = 18;
    cfg.task_core = 1;
    cfg.tag = "audio_start_gate";

    audio_element_handle_t element = audio_element_init(&cfg);
    if (!element) {
        free(gate);
        return NULL;
    }
    audio_element_setdata(element, gate);
    /*
     * Task cua element chay voi cmd_waiting_timeout = 0 va chi nhuong CPU o cho
     * process() block. Voi input_wait_time mac dinh = 0, audio_element_input()
     * tra ve ngay khi input tam rong -> task quay vong -> chet doi IDLE -> WDT.
     * Block ngan tren input rong giong i2s_stream de task nhuong CPU.
     */
    audio_element_set_input_timeout(element, pdMS_TO_TICKS(10));
    return element;
}

esp_err_t audio_start_gate_set_squeeze(audio_element_handle_t self,
                                       int keep_ms,
                                       int threshold)
{
    if (!self) {
        return ESP_ERR_INVALID_ARG;
    }
    audio_start_gate_t *g = audio_element_getdata(self);
    if (!g) {
        return ESP_ERR_INVALID_STATE;
    }

    if (keep_ms <= 0) {
        g->squeeze_keep_frames = 0;
        return ESP_OK;
    }
    if (threshold < 0) {
        threshold = 0;
    }
    if (threshold > 32767) {
        threshold = 32767;
    }

    g->squeeze_keep_frames = (int)(((int64_t)g->sample_rate * keep_ms) / 1000);
    if (g->squeeze_keep_frames <= 0) {
        g->squeeze_keep_frames = 1;
    }
    g->squeeze_thresh = threshold;
    return ESP_OK;
}

esp_err_t audio_start_gate_set_speed(audio_element_handle_t self, float speed)
{
    if (!self || speed < 0.5f || speed > 2.0f) {
        return ESP_ERR_INVALID_ARG;
    }
    audio_start_gate_t *g = audio_element_getdata(self);
    if (!g) {
        return ESP_ERR_INVALID_STATE;
    }
    g->speed = speed;
    return ESP_OK;
}
