// Simple audio player for SPIFFS MP3/AMR via ADF pipeline; provides sync and async play
#include "audio_player.h"
#include "esp_err.h"
#include "esp_log.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "esp_timer.h"
#include "audio_idf_version.h"
#include "audio_pipeline.h"
#include "audio_element.h"
#include "audio_event_iface.h"
#include "spiffs_stream.h"
#include "mp3_decoder.h"
#include "amr_decoder.h"
#include "i2s_stream.h"
#include "softgain.h"
#include "audio_start_gate.h"
#include "seq_spiffs_stream.h"
#include "dev_info.h"
#include "fs_guard.h"
#include "low_power_flow.h"
#include "esp_heap_caps.h"

#if (ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0))
#include "driver/i2s_std.h"
#include "driver/i2s_types.h"
#ifndef I2S_CLK_SRC_DEFAULT
#define I2S_CLK_SRC_DEFAULT 0
#endif
#endif

#define AUDIO_TIMEOUT_MS 1500 // 5秒超时

/* Do sau hai lan phat va so don vi cong viec toi da cua s_work_sem.
 *
 * AUDIO_Q_URGENT_LEN: giao dich realtime submit THANG vao day (khong qua tang
 * trung gian nao - xem audio_player_play_path_sequence_async_prio()), nen do
 * sau nay phai du chua backlog thuc te. Sau ~3-4s/ban tin, 16 tuong duong
 * ~1 phut ban tin don lai - qua nguong nay la he thong da bat thuong. */
#define AUDIO_Q_NORMAL_LEN  15
#define AUDIO_Q_URGENT_LEN  16

/* Chu ky lang nghe event cua pipeline. Cung la do tre toi da khi cat ngang
 * mot lan phat de nhuong cho thong bao giao dich moi. */
#define AUDIO_EVENT_POLL_MS  20

static const char *TAG_AP = "AUDIO_PLAYER";

/* DEBUG: heap tracing quanh moi lan tao/pha pipeline - de bat leak khi stress
 * test bien mat sau vai phut phat (bo/comment lai sau khi da xac dinh nguyen
 * nhan). Chu y: MP3/AMR decoder va DMA buffer cua i2s_stream can bo nho noi
 * bo (INTERNAL/DMA) - free heap tong (gom PSRAM) co the con nhieu trong khi
 * internal da can, day moi la thu can theo doi. */
static void ap_log_heap(const char *where, const char *detail)
{
    ESP_LOGW(TAG_AP,
             "HEAP[%s] %s: free8=%u internal=%u dma=%u largest_internal=%u min_internal=%u",
             where, detail ? detail : "",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
}

static TaskHandle_t s_async_task = NULL;
static void (*s_power_hook)(bool on) = NULL;
static audio_element_handle_t s_softgain = NULL;
static int s_softgain_percent = 100; // desired gain percent, applied when element exists
static bool s_power_on = false;
static QueueHandle_t audio_process_q = NULL; // lan thuong (NORMAL)
static QueueHandle_t s_urgent_q = NULL;      // lan uu tien (URGENT)
static SemaphoreHandle_t s_work_sem = NULL;  // dem so ban tin dang cho o ca 2 lan
static volatile bool s_urgent_active = false; // dang phat mot ban tin URGENT (khong tinh hang doi)

/*
 * Chen ngang: s_preempt_gen tang moi lan co yeu cau cat. Truoc khi lay viec ra
 * khoi hang doi, worker chup gen hien tai vao s_play_gen; lan phat dang chay bi
 * cat khi hai gia tri lech nhau. Chup TRUOC luc lay viec la co y: neu worker vua
 * kip lay mot ban tin NORMAL ra khoi hang doi truoc khi ham preempt xa hang doi,
 * ban tin do van bi cat dung nhu mong doi.
 */
static volatile uint32_t s_preempt_gen = 0;
static volatile uint32_t s_play_gen = 0;
static volatile bool s_current_abortable = false; // lan phat dang chay co cho cat khong

/*
 * Thoi gian phat toi thieu (xem AUDIO_MIN_PLAY_MS).
 *
 * s_play_start_us duoc dat NGAY SAU khi bat PA, tuc luc tieng thuc su bat dau
 * ra loa - khong phai luc lay ban tin ra khoi hang doi. Khac biet nay dang ke:
 * dung xong pipeline mat 200-270ms, neu tinh tu do thi gan het ngan sach 400ms
 * da bi tieu vao luc chua co tieng nao.
 *
 * s_preempt_soft cho biet yeu cau cat DANG CHO thuoc loai nao. Mot yeu cau
 * AUDIO_PREEMPT_NOW den sau se ha co nay xuong (manh hon thang), con mot yeu cau
 * SOFT den khi da co yeu cau khac dang cho thi khong duoc nang co len lai.
 */
static volatile int64_t s_play_start_us = 0;
static volatile bool s_preempt_soft = false;

// Track currently running pipeline so stop can interrupt it when requested
static audio_pipeline_handle_t s_current_pipeline = NULL;
static SemaphoreHandle_t s_current_pipeline_lock = NULL;
static bool s_current_stop_flag = false;

/* True khi lan phat dang chay can dung lai de nhuong duong. */
static inline bool audio_abort_requested(void)
{
    if (!s_current_abortable || s_preempt_gen == s_play_gen) {
        return false;
    }
    if (s_preempt_soft) {
        /* Yeu cau cat cua nguoi dung: giu lai cho den khi da phat du toi thieu.
         * Yeu cau khong bi bo, chi bi hoan - vong lap phat se hoi lai sau. */
        int64_t played_us = esp_timer_get_time() - s_play_start_us;
        if (played_us < (int64_t)AUDIO_MIN_PLAY_MS * 1000) {
            return false;
        }
    }
    return true;
}

/*============================= DAV Test Audio ===================================*/
/* Shared anti-pop timing for all MP3/AMR playback paths. */
#define AUDIO_ANTIPOP_I2S_SETTLE_MS       10
#define AUDIO_ANTIPOP_PA_SETTLE_MS         5
#define AUDIO_ANTIPOP_FADE_MS              20
#define AUDIO_ANTIPOP_POWER_OFF_GUARD_MS  10

/*
 * Voice prompts are all decoded to this format. Pre-configuring I2S to match
 * lets the common case skip the mid-stream i2s_stream_set_clk(), which always
 * pauses/reconfigures the I2S channel and injects a clock transient. Files that
 * differ still reclock as a fallback (the gate + PA-off masks that glitch).
 */
#define AUDIO_I2S_PRESET_RATE_HZ         22050
#define AUDIO_I2S_PRESET_BITS               16
#define AUDIO_I2S_PRESET_CH                  1

/*
 * Toc do doc. 1.0 = nguyen ban cua file MP3.
 *
 * Bo voice duoc render kha cham. Do dai thuc do tu chinh file MP3 (16 kbps,
 * 22050 Hz, 576 mau/khung = 26.122 ms/khung):
 *
 *      800.mp3 "tam tram"      601 ms / 2 am tiet = 0.30 s/am tiet
 *      44.mp3  "bon muoi bon"  810 ms / 3 am tiet = 0.27 s/am tiet
 *      t.mp3   "nghin"         496 ms / 1 am tiet
 *      money.mp3 "dong"        549 ms / 1 am tiet
 *
 * Toc do noi tu nhien la 0.18-0.20 s/am tiet. Cac file KHONG he co khoang lang
 * o dau hay cuoi (moi khung deu mang nang luong tieng noi) nen khong cat bot
 * duoc gi - cach duy nhat rut ngan ma khong sua file la keo nen truc thoi gian.
 *
 * Viec do do tang `gate` dam nhiem bang WSOLA: GIU NGUYEN CAO DO giong, khac han
 * cach tang sample rate cua I2S (cach do lam giong the the).
 *
 * Khi speed = 1.0 thi khong cap phat gi ca: khong ton them RAM/CPU.
 */
static float s_speed = 1.0f;

esp_err_t audio_player_set_speed(float speed)
{
    if (speed < AUDIO_SPEED_MIN) speed = AUDIO_SPEED_MIN;
    if (speed > AUDIO_SPEED_MAX) speed = AUDIO_SPEED_MAX;
    s_speed = speed;
    ESP_LOGI(TAG_AP, "Playback speed: %.2fx (pitch giu nguyen)", speed);
    return ESP_OK; // ap dung tu lan phat ke tiep
}

float audio_player_get_speed(void)
{
    return s_speed;
}

/*
 * Nen khoang lang giua cac tu.
 *
 * Do la khoang lang co san TRONG file voice, khong phai do firmware chen vao:
 * chuoi file duoc noi o muc byte va giai ma bang MOT decoder duy nhat nen giua
 * hai file khong he co do tre. Vi du r.mp3 (mien Bac) co 287 ms lang tuyet doi
 * (11 khung MP3 lien tiep co part2_3_length = 0) nam ngay sau tieng chuong.
 *
 * 120 ms du de giu lai nhip nghi giua cac ve cau ma van cat het phan thua.
 * Nguong 256/32768 ~ -42 dBFS: duoi hoac bang muc nay chac chan la lang, duoi
 * hong nen cua chinh bo giai ma MP3.
 */
#define AUDIO_SILENCE_KEEP_MS   120
#define AUDIO_SILENCE_THRESH    256

/* Cau hinh tang xu ly PCM. Phai goi TRUOC audio_pipeline_run(). */
static void audio_gate_configure(audio_element_handle_t gate)
{
    if (!gate) {
        return;
    }
    audio_start_gate_set_squeeze(gate, AUDIO_SILENCE_KEEP_MS,
                                 AUDIO_SILENCE_THRESH);
    audio_start_gate_set_speed(gate, s_speed);
}

static void audio_output_force_off(void)
{
    if (s_power_hook) {
        s_power_hook(false);
    }
    s_power_on = false;
}

static void audio_output_enable_pa(void)
{
    /*
     * Enable the PA over the initial I2S silence: the ring buffer starts empty
     * and the channel auto-clears to zero, so the DAC is emitting silence while
     * the PA turns on. Because I2S is pre-configured to the preset format, no
     * mid-stream clock change is needed and nothing here glitches the output.
     * The start gate then ramps the first PCM up from silence.
     */
    vTaskDelay(pdMS_TO_TICKS(AUDIO_ANTIPOP_I2S_SETTLE_MS));

    if (s_power_hook && !s_power_on) {
        s_power_hook(true);
        vTaskDelay(pdMS_TO_TICKS(AUDIO_ANTIPOP_PA_SETTLE_MS));
    }
    s_power_on = true;
}

static void audio_output_stop_antipop(void)
{
    if (s_power_on) {
        /* Disable the PA while the I2S clock is still present. */
        vTaskDelay(pdMS_TO_TICKS(AUDIO_ANTIPOP_POWER_OFF_GUARD_MS));
        if (s_power_hook) {
            s_power_hook(false);
        }
        s_power_on = false;
    }
}

static void audio_output_reclock_if_needed(audio_element_handle_t i2s,
                                           const audio_element_info_t *info)
{
    if (!i2s || !info || info->sample_rates <= 0 || info->bits <= 0 ||
        (info->channels != 1 && info->channels != 2)) {
        return;
    }

    /*
     * I2S was pre-configured to the preset format, so the common case needs no
     * reclock and thus no clock transient. Only reconfigure when a stream
     * actually differs (rare); the PA is already on, so this may click, but it
     * keeps unexpected files playing at the right pitch instead of failing.
     */
    if (info->sample_rates == AUDIO_I2S_PRESET_RATE_HZ &&
        info->bits == AUDIO_I2S_PRESET_BITS &&
        info->channels == AUDIO_I2S_PRESET_CH) {
        return;
    }

    ESP_LOGW(TAG_AP,
             "Stream %d Hz/%d ch/%d bit differs from preset; reclocking I2S",
             info->sample_rates, info->channels, info->bits);
    i2s_stream_set_clk(i2s, info->sample_rates, info->bits, info->channels);
}
/*================================================================*/

typedef struct {
    int type;
    char data[256];
    char *seq_data;      // ban sao tren heap cua danh sach URI (type==1); worker giai phong
    uint32_t tick;
    playDoneCb_t cb;
    QueueHandle_t reply; // 非空表示需要把结果写回该队列
    int count;           // sequence 播放的条目数（type==1 使用）
    int stop_flag;
    bool abortable;      // NORMAL: true; URGENT: false (khong bao gio bi cat)
} aud_msg_t;

/*
 * Ket thuc mot ban tin: tra bo nho danh sach URI, goi callback va tra ket qua ve
 * cho task dang cho. Bat buoc phai chay cho MOI ban tin - ke ca khi bi huy - vi
 * audio_player_play_*_sync() dang doi tren reply queue voi portMAX_DELAY.
 */
static void audio_msg_release(aud_msg_t *m, esp_err_t ret)
{
    if (m->seq_data) {
        free(m->seq_data);
        m->seq_data = NULL;
    }
    if (m->cb) {
        m->cb();
    }
    if (m->reply) {
        (void)xQueueSend(m->reply, &ret, 0);
    }
}

/* Dua mot ban tin vao lan tuong ung va bao cho worker biet co viec moi. */
static bool audio_submit(aud_msg_t *m, audio_prio_t prio, TickType_t wait)
{
    QueueHandle_t q = (prio == AUDIO_PRIO_URGENT) ? s_urgent_q : audio_process_q;
    if (!q || !s_work_sem) {
        return false;
    }
    /* Chi lan NORMAL moi cho cat ngang. Lan URGENT (thong bao bien dong so du)
     * khong bao gio bi cat - SRS Tingpay_FW03: "khong bao gom truong hop voice
     * dang thong bao bien dong so du moi", cac ban tin giao dich phat lan luot. */
    m->abortable = (prio != AUDIO_PRIO_URGENT);
    if (xQueueSend(q, m, wait) != pdTRUE) {
        return false;
    }
    xSemaphoreGive(s_work_sem);
    return true;
}

/* Xa toan bo ban tin NORMAL con dang cho, tra AUDIO_PLAYER_ABORTED cho nguoi goi. */
static void audio_cancel_pending_normal(void)
{
    aud_msg_t m;

    if (!audio_process_q) {
        return;
    }
    while (xQueueReceive(audio_process_q, &m, 0) == pdTRUE) {
        /* Tra lai don vi cong viec da cap luc submit de bo dem khong lech. */
        (void)xSemaphoreTake(s_work_sem, 0);
        ESP_LOGW(TAG_AP, "Cancel pending playback (preempted)");
        audio_msg_release(&m, AUDIO_PLAYER_ABORTED);
    }
}

void audio_player_preempt_normal(audio_preempt_mode_t mode)
{
    if (!s_async_task) {
        return; // player chua chay: khong co gi de cat
    }
    /* Xa hang doi truoc roi moi tang gen: xem giai thich o s_preempt_gen. */
    audio_cancel_pending_normal();

    if (mode == AUDIO_PREEMPT_NOW) {
        s_preempt_soft = false;
    } else if (s_preempt_gen == s_play_gen) {
        /* Chua co yeu cau nao dang cho -> yeu cau nay quyet dinh che do. Neu da
         * co roi thi giu nguyen: mot yeu cau SOFT khong duoc lam yeu di mot
         * yeu cau NOW dang cho. */
        s_preempt_soft = true;
    }
    s_preempt_gen++;
}

static esp_err_t play_once_blocking(const char *uri)
{
    ap_log_heap("play_once:before", uri);
    lp_flow_lock_busy();
    esp_err_t _ret = ESP_FAIL;
    bool aborted = false;
    bool dec_failed = false;
    do {
        /*============================= DAV Test APP Wifi TCP ===================================*/
        audio_output_force_off();
        /*================================================================*/
        int str_len = strlen(uri)+32;
        char *filename = malloc(str_len+1);
        if (!filename) { ESP_LOGE(TAG_AP, "malloc filename failed"); _ret = ESP_FAIL; break; }
        if(strncmp(uri, "/spiffs/", 8) == 0){
            memset(filename, 0, str_len+1);
            memcpy(filename, uri, strlen(uri));
        }else{
            if(config_get_language() == 0){
                snprintf(filename, str_len, "%s%s", "/spiffs/resource/VN/",uri);
            }else{
                snprintf(filename, str_len, "%s%s", "/spiffs/resource/EN/",uri);
            }
        }
        const char *dot = strrchr(filename, '.');
        bool is_amr = (dot && strcasecmp(dot, ".amr") == 0);

        audio_element_handle_t src = NULL, dec = NULL, gate = NULL;
        audio_element_handle_t gain = NULL, i2s = NULL;
        audio_pipeline_handle_t pipeline = NULL;

        struct stat st;
        if (stat(filename, &st) != 0) {
            ESP_LOGE(TAG_AP, "File not found: %s", filename);
            if (s_power_hook && s_power_on) { s_power_hook(false); s_power_on = false; }
            _ret = ESP_FAIL; break;
        }else{
            ESP_LOGI(TAG_AP, "File found: %s", filename);
        }
        spiffs_stream_cfg_t spiffs_cfg = SPIFFS_STREAM_CFG_DEFAULT();
        spiffs_cfg.type = AUDIO_STREAM_READER;
        spiffs_cfg.task_prio = 20;
        spiffs_cfg.task_core = 1;
        src = spiffs_stream_init(&spiffs_cfg);
        if (!src) { ESP_LOGE(TAG_AP, "spiffs_stream_init failed"); if (s_power_hook && s_power_on) { s_power_hook(false); s_power_on = false; } _ret = ESP_FAIL; break; }
        audio_element_set_uri(src, filename);

        if (is_amr) { amr_decoder_cfg_t amr_cfg = DEFAULT_AMR_DECODER_CONFIG(); dec = amr_decoder_init(&amr_cfg); }
        else { mp3_decoder_cfg_t mp3_cfg = DEFAULT_MP3_DECODER_CONFIG(); dec = mp3_decoder_init(&mp3_cfg); }
        if (!dec) { ESP_LOGE(TAG_AP, "decoder init failed"); ap_log_heap("play_once:decoder_init_failed", uri); audio_element_deinit(src); if (s_power_hook && s_power_on) { s_power_hook(false); s_power_on = false; } _ret = ESP_FAIL; break; }

        i2s_stream_cfg_t i2s_cfg = I2S_STREAM_CFG_DEFAULT();
        i2s_cfg.type = AUDIO_STREAM_WRITER;
#if (ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0))
        i2s_cfg.chan_cfg.role = I2S_ROLE_MASTER;
        i2s_cfg.std_cfg.clk_cfg.clk_src = I2S_CLK_SRC_PLL_160M;
        i2s_cfg.std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
        /* Pre-configure to the preset format so playback needs no mid-stream reclock. */
        i2s_cfg.std_cfg.clk_cfg.sample_rate_hz = AUDIO_I2S_PRESET_RATE_HZ;
        i2s_cfg.std_cfg.slot_cfg = (i2s_std_slot_config_t)
            I2S_STD_PHILIPS_SLOT_DEFAULT_ADF_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                    I2S_SLOT_MODE_MONO);
#endif
        i2s_cfg.out_rb_size = 8 * 1024;
        i2s_cfg.task_core = 1;
        i2s_cfg.task_prio = 20;
        i2s = i2s_stream_init(&i2s_cfg);
        if (!i2s) { ESP_LOGE(TAG_AP, "i2s_stream_init failed"); audio_element_deinit(src); audio_element_deinit(dec); if (s_power_hook && s_power_on) { s_power_hook(false); s_power_on = false; } _ret = ESP_FAIL; break; }

        softgain_cfg_t gcfg = SOFTGAIN_CFG_DEFAULT();
        gcfg.initial_percent = s_softgain_percent;
        gain = softgain_init(&gcfg);
        if (!gain) { ESP_LOGE(TAG_AP, "softgain_init failed"); audio_element_deinit(src); audio_element_deinit(dec); audio_element_deinit(i2s); if (s_power_hook && s_power_on) { s_power_hook(false); s_power_on = false; } _ret = ESP_FAIL; break; }
        s_softgain = gain;

        gate = audio_start_gate_init(AUDIO_I2S_PRESET_RATE_HZ, AUDIO_I2S_PRESET_CH, AUDIO_ANTIPOP_FADE_MS);
        if (!gate) { ESP_LOGE(TAG_AP, "audio_start_gate_init failed"); audio_element_deinit(src); audio_element_deinit(dec); audio_element_deinit(i2s); audio_element_deinit(gain); if (s_power_hook && s_power_on) { s_power_hook(false); s_power_on = false; } _ret = ESP_FAIL; break; }

        /* Nen khoang lang + doi toc do; phai dat truoc audio_pipeline_run(). */
        audio_gate_configure(gate);

        audio_pipeline_cfg_t pipeline_cfg = DEFAULT_AUDIO_PIPELINE_CONFIG();
        pipeline = audio_pipeline_init(&pipeline_cfg);
        if (!pipeline) { ESP_LOGE(TAG_AP, "audio_pipeline_init failed"); audio_element_deinit(src); audio_element_deinit(dec); audio_element_deinit(i2s); audio_element_deinit(gain); audio_element_deinit(gate); if (s_power_hook) s_power_hook(false); _ret = ESP_FAIL; break; }
        audio_pipeline_register(pipeline, src,  "src");
        audio_pipeline_register(pipeline, dec,  "dec");
        audio_pipeline_register(pipeline, gate, "gate");
        audio_pipeline_register(pipeline, gain, "gain");
        audio_pipeline_register(pipeline, i2s,  "i2s");
        const char *link[5] = {"src", "dec", "gate", "gain", "i2s"};
        audio_pipeline_link(pipeline, &link[0], 5);

        audio_event_iface_cfg_t evt_cfg = AUDIO_EVENT_IFACE_DEFAULT_CFG();
        evt_cfg.external_queue_size = 32; evt_cfg.internal_queue_size = 16; evt_cfg.queue_set_size = 32;
        audio_event_iface_handle_t evt = audio_event_iface_init(&evt_cfg);
        audio_pipeline_set_listener(pipeline, evt);

        fs_guard_take();
        audio_pipeline_run(pipeline);
        // register active pipeline for stop API
        if (!s_current_pipeline_lock) s_current_pipeline_lock = xSemaphoreCreateMutex();
        if (s_current_pipeline_lock) {
            xSemaphoreTake(s_current_pipeline_lock, portMAX_DELAY);
            s_current_pipeline = pipeline;
            xSemaphoreGive(s_current_pipeline_lock);
        }
        /*============================= DAV Test APP Wifi TCP ===================================*/
        /* PA on over the initial silence; the start gate ramps the first PCM in. */
        audio_output_enable_pa();
        /*================================================================*/
        /* Tu day tro di moi thuc su co tieng: bat dau dem AUDIO_MIN_PLAY_MS. */
        s_play_start_us = esp_timer_get_time();

        while (1) {
            audio_event_iface_msg_t msg;
            if (audio_event_iface_listen(evt, &msg, AUDIO_EVENT_POLL_MS / portTICK_PERIOD_MS) == ESP_OK) {
                if (msg.source_type == AUDIO_ELEMENT_TYPE_ELEMENT && msg.source == (void *) dec && msg.cmd == AEL_MSG_CMD_REPORT_MUSIC_INFO) {
                    audio_element_info_t music_info = {0};
                    audio_element_getinfo(dec, &music_info);
                    ESP_LOGI(TAG_AP, "Decoder info: %d Hz, %d ch, %d bit", music_info.sample_rates, music_info.channels, music_info.bits);
                    audio_output_reclock_if_needed(i2s, &music_info);
                }
                if (msg.source_type == AUDIO_ELEMENT_TYPE_ELEMENT && msg.source == (void *) i2s && msg.cmd == AEL_MSG_CMD_REPORT_STATUS && (((int)msg.data == AEL_STATUS_STATE_STOPPED) || ((int)msg.data == AEL_STATUS_STATE_FINISHED))) {
                    break;
                }
            }
            audio_element_state_t st = audio_element_get_state(i2s);
            if (st == AEL_STATE_FINISHED || st == AEL_STATE_STOPPED || st == AEL_STATE_ERROR) break;
            /* Loi mo/giai ma (vd MP3_DE_LIB "Memory exhausted" luc het heap) chi
             * lam [dec] vao AEL_STATE_ERROR va abort lan toi [gate] - KHONG bao
             * gio toi duoc i2s (i2s khong nhan duoc du lieu nen khong doi trang
             * thai) nen kiem tra rieng o day, neu khong vong lap tren treo vinh
             * vien (portMAX_DELAY o cac ham cho phan hoi phia tren), khoa luon
             * ca async_task - moi lenh phat tieng sau do deu treo theo. */
            if (audio_element_get_state(dec) == AEL_STATE_ERROR) {
                ESP_LOGE(TAG_AP, "Decoder error, aborting playback: %s", filename);
                dec_failed = true;
                break;
            }
            /* Nhuong duong cho thong bao giao dich moi. Thoat vong lap o day de
             * teardown ben duoi tat PA truoc, khong gay tieng "bup". */
            if (audio_abort_requested()) {
                ESP_LOGW(TAG_AP, "Playback preempted: %s", filename);
                aborted = true;
                break;
            }
        }

        /*============================= DAV Test APP Wifi TCP ===================================*/
        audio_output_stop_antipop();
        /*================================================================*/
        audio_pipeline_stop(pipeline);
        audio_pipeline_wait_for_stop(pipeline);
        audio_pipeline_terminate(pipeline);
        while (1) { audio_event_iface_msg_t drop; if (audio_event_iface_listen(evt, &drop, 0) != ESP_OK) break; }
        audio_pipeline_remove_listener(pipeline);
        audio_event_iface_destroy(evt);
        // clear active pipeline
        if (s_current_pipeline_lock) {
            xSemaphoreTake(s_current_pipeline_lock, portMAX_DELAY);
            if (s_current_pipeline == pipeline) s_current_pipeline = NULL;
            xSemaphoreGive(s_current_pipeline_lock);
        }
        audio_pipeline_deinit(pipeline);
        s_softgain = NULL;
        free(filename);
        fs_guard_give();

        _ret = aborted ? AUDIO_PLAYER_ABORTED : (dec_failed ? ESP_FAIL : ESP_OK);
    } while (0);

    ap_log_heap("play_once:after", uri);
    // 统一释放低功耗锁，延后少许更稳健（避免立刻回睡）
    vTaskDelay(pdMS_TO_TICKS(50));
    lp_flow_unlock_busy();
    return _ret;
}

esp_err_t audio_player_play_sync_prio(const char *uri, audio_prio_t prio)
{
    if (!uri || !*uri) return ESP_ERR_INVALID_ARG;
    if (audio_player_init() != ESP_OK) return ESP_ERR_NO_MEM;
    // 通过消息队列提交到播放线程，并阻塞等待结果
    aud_msg_t m = {0};
    m.type = 0;
    strncpy(m.data, uri, sizeof(m.data) - 1);
    QueueHandle_t rsp = xQueueCreate(1, sizeof(esp_err_t));
    if (!rsp) return ESP_ERR_NO_MEM;
    m.reply = rsp;
    if (!audio_submit(&m, prio, portMAX_DELAY)) {
        vQueueDelete(rsp);
        return ESP_FAIL;
    }
    esp_err_t ret = ESP_FAIL;
    if (xQueueReceive(rsp, &ret, portMAX_DELAY) != pdTRUE) {
        ret = ESP_FAIL;
    }
    vQueueDelete(rsp);
    return ret;
}

esp_err_t audio_player_play_sync(const char *uri)
{
    return audio_player_play_sync_prio(uri, AUDIO_PRIO_NORMAL);
}

// Internal: sequence playback (all MP3/AMR must share decoder chosen by first file extension)
static esp_err_t play_sequence_blocking(const char *uris, int count)
{
    ap_log_heap("play_seq:before", uris);
    lp_flow_lock_busy();
    esp_err_t _ret = ESP_FAIL;
    bool aborted = false;
    bool dec_failed = false;
    do {
        /*============================= DAV Test APP Wifi TCP ===================================*/
        audio_output_force_off();
        /*================================================================*/
        // Determine decoder by first extension (.amr vs others -> mp3)
        const char *first = &uris[0];
        const char *dot = strrchr(first, '.');
        bool is_amr = (dot && strcasecmp(dot, ".amr") == 0);

        audio_element_handle_t src = NULL, dec = NULL, gate = NULL;
        audio_element_handle_t gain = NULL, i2s = NULL;
        audio_pipeline_handle_t pipeline = NULL;

        // Init sequence source
        seq_spiffs_cfg_t scfg = { .uris = uris, .count = count, .task_stack = 4096, .task_prio = 20, .task_core = 1 };
        src = seq_spiffs_stream_init(&scfg);
        if (!src) { ESP_LOGE(TAG_AP, "seq_spiffs_stream_init failed"); _ret = ESP_FAIL; break; }

#if 1
        if (is_amr) {
            amr_decoder_cfg_t amr_cfg = DEFAULT_AMR_DECODER_CONFIG();
            dec = amr_decoder_init(&amr_cfg);
        } else {
            mp3_decoder_cfg_t mp3_cfg = DEFAULT_MP3_DECODER_CONFIG();
            dec = mp3_decoder_init(&mp3_cfg);
        }
        if (!dec) {
            ESP_LOGE(TAG_AP, "decoder init failed");
            ap_log_heap("play_seq:decoder_init_failed", uris);
            audio_element_deinit(src);
            if (s_power_hook && s_power_on) { s_power_hook(false); s_power_on = false; }
            _ret = ESP_FAIL;
            break;
        }

        i2s_stream_cfg_t i2s_cfg = I2S_STREAM_CFG_DEFAULT();
        i2s_cfg.type = AUDIO_STREAM_WRITER;
#if (ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0))
        // ESP32-S3: force SoC as I2S master and output clocks with proper clock source
        i2s_cfg.chan_cfg.role = I2S_ROLE_MASTER; // ensure master
        i2s_cfg.std_cfg.clk_cfg.clk_src = I2S_CLK_SRC_PLL_160M;
        i2s_cfg.std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256; // ES8311/ES7311 typical 256fs
    /* Pre-configure to the preset format so playback needs no mid-stream reclock. */
    i2s_cfg.std_cfg.clk_cfg.sample_rate_hz = AUDIO_I2S_PRESET_RATE_HZ;
    i2s_cfg.std_cfg.slot_cfg = (i2s_std_slot_config_t)
        I2S_STD_PHILIPS_SLOT_DEFAULT_ADF_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                I2S_SLOT_MODE_MONO);
#endif
        // Slightly larger I2S ringbuffer to avoid backpressure on event queues
        i2s_cfg.out_rb_size = 8 * 1024;
        i2s_cfg.task_core = 1;
        i2s_cfg.task_prio = 20;
        i2s = i2s_stream_init(&i2s_cfg);
        if (!i2s) {
            ESP_LOGE(TAG_AP, "i2s_stream_init failed");
            audio_element_deinit(src);
            audio_element_deinit(dec);
            if (s_power_hook && s_power_on) { s_power_hook(false); s_power_on = false; }
            _ret = ESP_FAIL;
            break;
        }

        // Insert softgain between decoder and i2s
        softgain_cfg_t gcfg = SOFTGAIN_CFG_DEFAULT();
        gcfg.initial_percent = s_softgain_percent;
        gain = softgain_init(&gcfg);
        if (!gain) {
            ESP_LOGE(TAG_AP, "softgain_init failed");
            audio_element_deinit(src);
            audio_element_deinit(dec);
            audio_element_deinit(i2s);
            if (s_power_hook && s_power_on) { s_power_hook(false); s_power_on = false; }
            _ret = ESP_FAIL;
            break;
        }
        s_softgain = gain;

        gate = audio_start_gate_init(AUDIO_I2S_PRESET_RATE_HZ, AUDIO_I2S_PRESET_CH, AUDIO_ANTIPOP_FADE_MS);
        if (!gate) {
            ESP_LOGE(TAG_AP, "audio_start_gate_init failed");
            audio_element_deinit(src);
            audio_element_deinit(dec);
            audio_element_deinit(i2s);
            audio_element_deinit(gain);
            if (s_power_hook && s_power_on) { s_power_hook(false); s_power_on = false; }
            _ret = ESP_FAIL;
            break;
        }

        /* Nen khoang lang + doi toc do; phai dat truoc audio_pipeline_run(). */
        audio_gate_configure(gate);

        audio_pipeline_cfg_t pipeline_cfg = DEFAULT_AUDIO_PIPELINE_CONFIG();
        pipeline = audio_pipeline_init(&pipeline_cfg);
        if (!pipeline) {
            ESP_LOGE(TAG_AP, "audio_pipeline_init failed");
            audio_element_deinit(src);
            audio_element_deinit(dec);
            audio_element_deinit(i2s);
            audio_element_deinit(gain);
            audio_element_deinit(gate);
            if (s_power_hook) s_power_hook(false);
            _ret = ESP_FAIL;
            break;
        }
        audio_pipeline_register(pipeline, src,  "src");
        audio_pipeline_register(pipeline, dec,  "dec");
        audio_pipeline_register(pipeline, gate, "gate");
        audio_pipeline_register(pipeline, gain, "gain");
        audio_pipeline_register(pipeline, i2s,  "i2s");
        const char *link[5] = {"src", "dec", "gate", "gain", "i2s"};
        audio_pipeline_link(pipeline, &link[0], 5);

        audio_event_iface_cfg_t evt_cfg = AUDIO_EVENT_IFACE_DEFAULT_CFG();
        // Avoid external queue overflow under bursty element events
        evt_cfg.external_queue_size = 32;
        evt_cfg.internal_queue_size = 16;
        evt_cfg.queue_set_size = 32;
        audio_event_iface_handle_t evt = audio_event_iface_init(&evt_cfg);
        audio_pipeline_set_listener(pipeline, evt);

        fs_guard_take();
        audio_pipeline_run(pipeline);
        /* Dang ky pipeline dang chay de audio_player_stop() cat duoc ca chuoi
         * nhieu file, khong chi file don. */
        if (!s_current_pipeline_lock) s_current_pipeline_lock = xSemaphoreCreateMutex();
        if (s_current_pipeline_lock) {
            xSemaphoreTake(s_current_pipeline_lock, portMAX_DELAY);
            s_current_pipeline = pipeline;
            xSemaphoreGive(s_current_pipeline_lock);
        }
        /* PA on over the initial silence; the start gate ramps the first PCM in. */
        audio_output_enable_pa();
        /* Tu day tro di moi thuc su co tieng: bat dau dem AUDIO_MIN_PLAY_MS. */
        s_play_start_us = esp_timer_get_time();

        while (1) {
            audio_event_iface_msg_t msg;
        if (audio_event_iface_listen(evt, &msg, AUDIO_EVENT_POLL_MS / portTICK_PERIOD_MS) == ESP_OK) {
            if (msg.source_type == AUDIO_ELEMENT_TYPE_ELEMENT && msg.source == (void *) dec
                && msg.cmd == AEL_MSG_CMD_REPORT_MUSIC_INFO) {
                audio_element_info_t music_info = {0};
                audio_element_getinfo(dec, &music_info);
                ESP_LOGI(TAG_AP, "Decoder info: %d Hz, %d ch, %d bit",
                    music_info.sample_rates, music_info.channels, music_info.bits);
                audio_output_reclock_if_needed(i2s, &music_info);
            }
            if (msg.source_type == AUDIO_ELEMENT_TYPE_ELEMENT && msg.source == (void *) i2s
                && msg.cmd == AEL_MSG_CMD_REPORT_STATUS
                && (((int)msg.data == AEL_STATUS_STATE_STOPPED) || ((int)msg.data == AEL_STATUS_STATE_FINISHED))) {
                break;
            }
        }
        audio_element_state_t st = audio_element_get_state(i2s);
        if (st == AEL_STATE_FINISHED || st == AEL_STATE_STOPPED || st == AEL_STATE_ERROR) break;
        /* Loi decoder khong bao gio toi duoc i2s - xem giai thich day du o
         * play_once_blocking(). Bat buoc kiem tra rieng, neu khong vong lap
         * treo vinh vien va khoa ca async_task. */
        if (audio_element_get_state(dec) == AEL_STATE_ERROR) {
            ESP_LOGE(TAG_AP, "Decoder error, aborting sequence playback");
            dec_failed = true;
            break;
        }
        /* Nhuong duong cho thong bao giao dich moi (xem play_once_blocking). */
        if (audio_abort_requested()) {
            ESP_LOGW(TAG_AP, "Sequence preempted");
            aborted = true;
            break;
        }
    }

    /*============================= DAV Test APP Wifi TCP ===================================*/
    audio_output_stop_antipop();
    /*================================================================*/
    audio_pipeline_stop(pipeline);
    audio_pipeline_wait_for_stop(pipeline);
    audio_pipeline_terminate(pipeline);
    // Drain any leftover events to free external queue
    while (1) {
        audio_event_iface_msg_t drop;
        if (audio_event_iface_listen(evt, &drop, 0) != ESP_OK) break;
    }
    audio_pipeline_remove_listener(pipeline);
    audio_event_iface_destroy(evt);
    if (s_current_pipeline_lock) {
        xSemaphoreTake(s_current_pipeline_lock, portMAX_DELAY);
        if (s_current_pipeline == pipeline) s_current_pipeline = NULL;
        xSemaphoreGive(s_current_pipeline_lock);
    }
    audio_pipeline_deinit(pipeline);
    s_softgain = NULL;
    fs_guard_give();

    _ret = aborted ? AUDIO_PLAYER_ABORTED : (dec_failed ? ESP_FAIL : ESP_OK);
    } while (0);

    ap_log_heap("play_seq:after", uris);
    // 统一释放低功耗锁，延后少许更稳健（避免立刻回睡）
    vTaskDelay(pdMS_TO_TICKS(50));
    lp_flow_unlock_busy();
    return _ret;
#else
    if (is_amr) {
        amr_decoder_cfg_t amr_cfg = DEFAULT_AMR_DECODER_CONFIG();
        dec = amr_decoder_init(&amr_cfg);
    } else {
        mp3_decoder_cfg_t mp3_cfg = DEFAULT_MP3_DECODER_CONFIG();
        dec = mp3_decoder_init(&mp3_cfg);
    }
    if (!dec) { audio_element_deinit(seq); return ESP_FAIL; }

    i2s_stream_cfg_t i2s_cfg = I2S_STREAM_CFG_DEFAULT();
    i2s_cfg.type = AUDIO_STREAM_WRITER;
#if (ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0))
        // ESP32-S3: force SoC as I2S master and output clocks with proper clock source
        i2s_cfg.chan_cfg.role = I2S_ROLE_MASTER; // ensure master
        i2s_cfg.std_cfg.clk_cfg.clk_src = I2S_CLK_SRC_PLL_160M;
        i2s_cfg.std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256; // ES8311/ES7311 typical 256fs
    /* Pre-configure to the preset format so playback needs no mid-stream reclock. */
    i2s_cfg.std_cfg.clk_cfg.sample_rate_hz = AUDIO_I2S_PRESET_RATE_HZ;
    i2s_cfg.std_cfg.slot_cfg = (i2s_std_slot_config_t)
        I2S_STD_PHILIPS_SLOT_DEFAULT_ADF_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                I2S_SLOT_MODE_MONO);
#endif
    // Slightly larger I2S ringbuffer to avoid backpressure on event queues
    i2s_cfg.out_rb_size = 8 * 1024;
    i2s = i2s_stream_init(&i2s_cfg);
    if (!i2s) { audio_element_deinit(seq); audio_element_deinit(dec); return ESP_FAIL; }

    // gpio_hal_iomux_func_sel(GPIO_PIN_MUX_REG[GPIO_NUM_17], PIN_FUNC_GPIO);
    // gpio_set_direction(GPIO_NUM_17, GPIO_MODE_OUTPUT);
    // esp_rom_gpio_connect_out_signal(GPIO_NUM_17, I2S0O_SD_OUT_IDX, 1, 0);

    softgain_cfg_t gcfg = SOFTGAIN_CFG_DEFAULT();
    gain = softgain_init(&gcfg);
    if (!gain) { audio_element_deinit(seq); audio_element_deinit(dec); audio_element_deinit(i2s); return ESP_FAIL; }
    s_softgain = gain;
    softgain_set_gain_percent(s_softgain, s_softgain_percent);

    audio_pipeline_cfg_t pcfg = DEFAULT_AUDIO_PIPELINE_CONFIG();
    pipeline = audio_pipeline_init(&pcfg);
    if (!pipeline) { audio_element_deinit(seq); audio_element_deinit(dec); audio_element_deinit(i2s); audio_element_deinit(gain); return ESP_FAIL; }
    audio_pipeline_register(pipeline, seq,  "seq");
    audio_pipeline_register(pipeline, dec,  "dec");
    audio_pipeline_register(pipeline, gain, "gain");
    audio_pipeline_register(pipeline, i2s,  "i2s");
    const char *link[4] = {"seq","dec","gain","i2s"};
    audio_pipeline_link(pipeline, link, 4);

    audio_event_iface_cfg_t evt_cfg = AUDIO_EVENT_IFACE_DEFAULT_CFG();
    evt_cfg.external_queue_size = 32;
    evt_cfg.internal_queue_size = 16;
    evt_cfg.queue_set_size = 32;
    audio_event_iface_handle_t evt = audio_event_iface_init(&evt_cfg);
    audio_pipeline_set_listener(pipeline, evt);
    audio_pipeline_run(pipeline);

    while (1) {
        audio_event_iface_msg_t msg;
        if (audio_event_iface_listen(evt, &msg, 100 / portTICK_PERIOD_MS) == ESP_OK) {
            if (msg.source_type == AUDIO_ELEMENT_TYPE_ELEMENT && msg.source == (void*)dec && msg.cmd == AEL_MSG_CMD_REPORT_MUSIC_INFO) {
                audio_element_info_t info={0};
                audio_element_getinfo(dec,&info);
                i2s_stream_set_clk(i2s, info.sample_rates, info.bits, info.channels);
                if (s_power_hook && !s_power_on) { s_power_hook(true); s_power_on = true; }
            }
            if (msg.source_type == AUDIO_ELEMENT_TYPE_ELEMENT && msg.source == (void*)i2s && msg.cmd == AEL_MSG_CMD_REPORT_STATUS && (((int)msg.data == AEL_STATUS_STATE_STOPPED) || ((int)msg.data == AEL_STATUS_STATE_FINISHED))) {
                break;
            }
        }
        audio_element_state_t st = audio_element_get_state(i2s);
        if (st == AEL_STATE_FINISHED || st == AEL_STATE_STOPPED || st == AEL_STATE_ERROR) break;
    }

    audio_pipeline_stop(pipeline);
    audio_pipeline_wait_for_stop(pipeline);
    audio_pipeline_terminate(pipeline);
    audio_event_iface_destroy(evt);
    audio_pipeline_deinit(pipeline);
    s_softgain = NULL;
    if (s_power_hook && s_power_on) { s_power_hook(false); s_power_on = false; }
    return ESP_OK;
#endif
}


static void async_task(void *arg)
{
    aud_msg_t m;
    while (1) {
        // Cho co viec (bat ky lan nao), sau do luon phuc vu lan uu tien truoc.
        if (xSemaphoreTake(s_work_sem, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        /* Chup gen TRUOC khi lay viec: xem giai thich o s_preempt_gen. */
        s_play_gen = s_preempt_gen;
        /* Khong con yeu cau cat nao dang cho -> don co che do cho lan phat moi. */
        s_preempt_soft = false;
        s_play_start_us = esp_timer_get_time();
        if (xQueueReceive(s_urgent_q, &m, 0) != pdTRUE &&
            xQueueReceive(audio_process_q, &m, 0) != pdTRUE) {
            continue; // ban tin da bi huy trong luc dang cho
        }

        uint32_t current_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
        if(m.tick != 0 && (current_ms - m.tick > AUDIO_TIMEOUT_MS)){
            ESP_LOGI(TAG_AP, "timeout[%ld]",m.tick);
            audio_msg_release(&m, ESP_ERR_TIMEOUT);
            continue;
        }

        s_current_abortable = m.abortable;
        s_urgent_active = !m.abortable;
        esp_err_t ret = ESP_OK;
        if (m.type == 0) {
            if(m.stop_flag){s_current_stop_flag = true;}
            ret = play_once_blocking(m.data);
            if(s_current_stop_flag){s_current_stop_flag = false;}
        } else if (m.type == 1) {
            const char *sequence = m.seq_data ? m.seq_data : m.data;
            ret = play_sequence_blocking(sequence, m.count);
        }
        s_current_abortable = false;
        s_urgent_active = false;

        audio_msg_release(&m, ret);
    }
}

esp_err_t audio_player_init(void)
{
    if (!audio_process_q) audio_process_q = xQueueCreate(AUDIO_Q_NORMAL_LEN, sizeof(aud_msg_t));
    if (!s_urgent_q)      s_urgent_q      = xQueueCreate(AUDIO_Q_URGENT_LEN, sizeof(aud_msg_t));
    if (!s_work_sem)      s_work_sem      = xSemaphoreCreateCounting(
                                                AUDIO_Q_NORMAL_LEN + AUDIO_Q_URGENT_LEN, 0);
    if (!s_current_pipeline_lock) s_current_pipeline_lock = xSemaphoreCreateMutex();
    if (!audio_process_q || !s_urgent_q || !s_work_sem) {
        ESP_LOGE(TAG_AP, "audio_player_init: out of memory");
        return ESP_ERR_NO_MEM;
    }
    if (!s_async_task) xTaskCreate(async_task, "ap_async", 5120, NULL, 5, &s_async_task);
    return ESP_OK;
}

esp_err_t audio_player_play_sequence_sync(const char *uris, int level)
{
    if (audio_player_init() != ESP_OK) return ESP_ERR_NO_MEM;
    if (!uris || level < 0) return ESP_ERR_INVALID_ARG;
    aud_msg_t m = {0};
    m.type = 1;
    m.count = 1;
    if(level == 0){m.tick = xTaskGetTickCount()* portTICK_PERIOD_MS;} // 兼容旧用法
    strncpy(m.data, uris, sizeof(m.data) - 1);
    (void)audio_submit(&m, AUDIO_PRIO_NORMAL, 0);

    return ESP_OK;
}

esp_err_t audio_player_play_path_sequence_sync_prio(const char *uris,
                                                    audio_prio_t prio)
{
    if (!uris || !*uris) return ESP_ERR_INVALID_ARG;
    if (audio_player_init() != ESP_OK) return ESP_ERR_NO_MEM;

    /* Danh sach URI phai song tren heap: worker doc no o task khac va - voi lan
     * uu tien - co the doc sau khi khung stack cua nguoi goi da bien mat. */
    char *seq = strdup(uris);
    if (!seq) return ESP_ERR_NO_MEM;

    QueueHandle_t rsp = xQueueCreate(1, sizeof(esp_err_t));
    if (!rsp) {
        free(seq);
        return ESP_ERR_NO_MEM;
    }

    aud_msg_t m = {0};
    m.type = 1;
    m.seq_data = seq;
    m.reply = rsp;
    m.count = 1;

    if (!audio_submit(&m, prio, portMAX_DELAY)) {
        free(seq);
        vQueueDelete(rsp);
        return ESP_FAIL;
    }

    esp_err_t ret = ESP_FAIL;
    if (xQueueReceive(rsp, &ret, portMAX_DELAY) != pdTRUE) {
        ret = ESP_FAIL;
    }
    vQueueDelete(rsp);
    return ret;
}

esp_err_t audio_player_play_path_sequence_async_prio(const char *uris,
                                                      audio_prio_t prio)
{
    if (!uris || !*uris) return ESP_ERR_INVALID_ARG;
    if (audio_player_init() != ESP_OK) return ESP_ERR_NO_MEM;

    char *seq = strdup(uris);
    if (!seq) return ESP_ERR_NO_MEM;

    aud_msg_t m = {0};
    m.type = 1;
    m.seq_data = seq;
    m.count = 1;
    /* m.reply = NULL: khong ai cho phan hoi - audio_msg_release() van tu giai
     * phong seq_data sau khi phat xong, khong leak. */

    if (!audio_submit(&m, prio, 0)) {
        free(seq);
        return ESP_FAIL;
    }
    return ESP_OK;
}

int audio_player_urgent_pending_count(void)
{
    int n = (int)(s_urgent_q ? uxQueueMessagesWaiting(s_urgent_q) : 0);
    if (s_urgent_active) {
        n += 1;
    }
    return n;
}

esp_err_t audio_player_play_path_sequence_sync(const char *uris)
{
    return audio_player_play_path_sequence_sync_prio(uris, AUDIO_PRIO_NORMAL);
}

esp_err_t audio_player_play_async(const char *uri, int level)
{
    if (audio_player_init() != ESP_OK) return ESP_ERR_NO_MEM;
    if (!uri || !*uri) return ESP_ERR_INVALID_ARG;

    aud_msg_t m = {0};
    m.type = 0;
    strncpy(m.data, uri, sizeof(m.data) - 1);
    if(level == 0){m.tick = xTaskGetTickCount()* portTICK_PERIOD_MS;}

    (void)audio_submit(&m, AUDIO_PRIO_NORMAL, 0);

    return ESP_OK;
}

// 新增：异步播放且可停止
esp_err_t audio_player_play_async_stoppable(const char *uri, int level)
{
    if (audio_player_init() != ESP_OK) return ESP_ERR_NO_MEM;
    if (!uri || !*uri) return ESP_ERR_INVALID_ARG;

    aud_msg_t m = {0};
    m.type = 0;
    m.stop_flag = 1;
    strncpy(m.data, uri, sizeof(m.data) - 1);
    if(level == 0){m.tick = xTaskGetTickCount()* portTICK_PERIOD_MS;}
    // mark message with reply queue so caller can get status if desired (not used here)
    (void)audio_submit(&m, AUDIO_PRIO_NORMAL, 0);

    return ESP_OK;
}

esp_err_t audio_player_play_asyncCB(const char *uri, playDoneCb_t cb)
{
    if (audio_player_init() != ESP_OK) return ESP_ERR_NO_MEM;
    if (!uri || !*uri) return ESP_ERR_INVALID_ARG;

    aud_msg_t m = {0};
    m.type = 0;
    m.cb = cb;
    strncpy(m.data, uri, sizeof(m.data) - 1);
    (void)audio_submit(&m, AUDIO_PRIO_NORMAL, 0);

    return ESP_OK;
}

esp_err_t audio_player_stop(void)
{
    if (!s_current_stop_flag) return ESP_FAIL;
    // If no pipeline tracking is available, nothing to do
    if (!s_current_pipeline_lock) return ESP_OK;

    // Stop the pipeline if present
    if (xSemaphoreTake(s_current_pipeline_lock, (TickType_t)10) == pdTRUE) {
        audio_pipeline_handle_t p = s_current_pipeline;
        if (p) {
            ESP_LOGI(TAG_AP, "Stopping active audio pipeline");
            audio_pipeline_stop(p);
            audio_pipeline_wait_for_stop(p);
            // Do NOT terminate/deinit here; the play task will perform cleanup and clear s_current_pipeline.
        }
        xSemaphoreGive(s_current_pipeline_lock);
    }

    // Wait briefly for the play task to clear the pipeline pointer (max 500ms)
    const TickType_t wait_tick = pdMS_TO_TICKS(50);
    const int max_iters = 10; // 10*50ms = 500ms
    for (int i = 0; i < max_iters; ++i) {
        bool cleared = false;
        if (xSemaphoreTake(s_current_pipeline_lock, (TickType_t)10) == pdTRUE) {
            cleared = (s_current_pipeline == NULL);
            xSemaphoreGive(s_current_pipeline_lock);
            if (cleared) return ESP_OK;
        }
        vTaskDelay(wait_tick);
    }

    ESP_LOGW(TAG_AP, "audio_player_stop: timeout waiting for play task to clear pipeline");
    return ESP_OK;
}

void audio_player_set_power_hook(void (*hook)(bool on))
{
    s_power_hook = hook;
}

bool audio_player_is_amp_on(void)
{
    return s_power_on;
}

esp_err_t audio_player_set_softgain_percent(int percent)
{
    if (percent < 0) percent = 0;
    if (percent > 200) percent = 200;
    s_softgain_percent = percent;
    // if (s_softgain) {
    //     return softgain_set_gain_percent(s_softgain, percent);
    // }
    return ESP_OK; // no active element; will apply on next playback
}

esp_err_t play_mp3_uri(const char *uri)
{
    // 改为使用统一的 audio_player，同步阻塞播放
    if (!uri || !*uri) return ESP_ERR_INVALID_ARG;
    return audio_player_play_sync(uri);
}
