#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"

#include "soundbox_buttons.h"
#include "soundbox_audio_res.h"
#include "soundbox_function.h"
#include "battery_charger.h"
#include "at_server.h"
#include "factory.h"
#include "led_task.h"
#include "power_ctrl.h"
#include "audio_player.h"
#include "low_power_flow.h"

#include "app_device.h"
#include "volume_ctrl.h"
#include "wifi_tcp.h"
#include "mqtt_ctrl.h"
#include "app_process.h"
#include "audio_PlayMP3.h"
#include "data_login.h"
#include "agent.h"
#include "transaction_handle.h"
#include "ota_handler.h"
#include "factory.h"
#include "fs_guard.h"
//factory
#include "factory_core.h"
#include "factory_cmds.h"

//factory
extern void factory_core_at_response(const char *fmt, ...);
int key_test_flag_factory_mode = 0;

static const char *TAG = "APP_PROCESS";

static QueueHandle_t s_process_q = NULL;      // nut bam / pin / timer noi bo
static QueueHandle_t s_process_mqtt_q = NULL; // rieng cho MQTT (giao dich...), process_task luon lay truoc
static SemaphoreHandle_t s_process_work_sem = NULL; // dem tong so viec dang cho o ca 2 hang doi

/* DEBUG: heap tracing quanh s_process_q - de bat leak khi stress test bien mat
 * sau vai phut phat (bo/comment lai sau khi da xac dinh nguyen nhan). */
static void ap_log_heap(const char *where)
{
    ESP_LOGW(TAG,
             "HEAP[%s] free8=%u internal=%u largest_internal=%u min_internal=%u q_waiting=%u mqtt_q_waiting=%u",
             where,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)(s_process_q ? uxQueueMessagesWaiting(s_process_q) : 0),
             (unsigned)(s_process_mqtt_q ? uxQueueMessagesWaiting(s_process_mqtt_q) : 0));
}

static bool process_q_send_normal(const app_msg_t *m, TickType_t wait)
{
    if (!s_process_q || !s_process_work_sem) {
        return false;
    }
    if (xQueueSend(s_process_q, m, wait) != pdTRUE) {
        return false;
    }
    xSemaphoreGive(s_process_work_sem);
    return true;
}

static bool process_q_send_normal_from_isr(const app_msg_t *m)
{
    if (!s_process_q || !s_process_work_sem) {
        return false;
    }
    if (xQueueSendFromISR(s_process_q, m, NULL) != pdTRUE) {
        return false;
    }
    xSemaphoreGiveFromISR(s_process_work_sem, NULL);
    return true;
}

/* Hang doi rieng cho MQTT: process_task luon lay hang doi nay TRUOC hang doi
 * nut bam, nen giao dich khong bao gio bi ket sau mot loat su kien bam nut. */
static bool process_q_send_mqtt(const app_msg_t *m, TickType_t wait)
{
    if (!s_process_mqtt_q || !s_process_work_sem) {
        return false;
    }
    if (xQueueSend(s_process_mqtt_q, m, wait) != pdTRUE) {
        return false;
    }
    xSemaphoreGive(s_process_work_sem);
    return true;
}

uint8_t state_off = 0;
static bool s_volup_held = false;
static bool s_func_held  = false;
static bool s_factory_armed = false;
static esp_timer_handle_t s_factory_combo_timer = NULL;   // ~3s giu ca 2 nut
static esp_timer_handle_t s_factory_confirm_timer = NULL; // 10s cho FUNC xac nhan
static const uint64_t FACTORY_COMBO_HOLD_US   = 3ULL * 1000000ULL;
static const uint64_t FACTORY_CONFIRM_WAIT_US = 10ULL * 1000000ULL;

// Broker/credentials/topics for the oneM2M/VNPT MQTT flow (docs/AGENT_FLOW.md).
#define AGENT_MQTT_BROKER_HOST "oneiot.com.vn"
#define AGENT_MQTT_BROKER_PORT 2007

// 4 topic oneM2M dung de nhan dien message Sub_req/Sub_Resp tu queue; duoc
// dien boi mqtt_bootstrap_task() sau khi Agent_IotPrepare() thanh cong.
static topic_mqtt s_oneM2M_topics = {0};


// ===== MQTT bootstrap: xin token (hoac dung dinh danh da luu) + Agent_IotPrepare + start MQTT =====
// Chay tren task rieng vi Https_Get_DeviceRequest co the block ~15-20s, khong duoc
// chan process_task (con phai xu ly phim/pin). Ket qua bao ve queue chinh qua
// WIFI_EVT_MQTT_BOOTSTRAP_OK/_FAILED de process_task la noi DUY NHAT cap nhat s_app_state.
static void mqtt_bootstrap_task(void *arg)
{
    (void)arg;
    connected_inf inf = {0};
    bool have_identity = false;

    get_data_login();
    if (is_reset_factory_flag_set() && g_data_login.deviceID[0] != '\0' && g_data_login.token[0] != '\0') {
        ESP_LOGI(TAG, "MQTT bootstrap: using saved device identity (skip HTTP token request)");
        strncpy(inf.device_id, g_data_login.deviceID, sizeof(inf.device_id) - 1);
        strncpy(inf.device_name, g_data_login.deviceName, sizeof(inf.device_name) - 1);
        strncpy(inf.accessToken, g_data_login.token, sizeof(inf.accessToken) - 1);
        have_identity = true;
    } else {
        ESP_LOGI(TAG, "MQTT bootstrap: requesting device token via HTTP...");

        for (int attempt = 1; attempt <= 3; ++attempt) {
            ESP_LOGI(TAG, "MQTT bootstrap: HTTP token request attempt %d/3", attempt);
            bool got_token = Https_Get_DeviceRequest(app_device_sn(), &inf);
            if (got_token && inf.device_id[0] != '\0' && inf.accessToken[0] != '\0') {
                have_identity = true;
                break;
            }
            ESP_LOGW(TAG, "MQTT bootstrap: HTTP token request failed (attempt %d)", attempt);
            vTaskDelay(pdMS_TO_TICKS(2000)); // wait 2s before retry
        }
        // bool got_token = Https_Get_DeviceRequest(app_device_sn(), &inf);
        // have_identity = got_token && (inf.device_id[0] != '\0' && inf.accessToken[0] != '\0');
    }

    app_msg_t m = { .src = MSG_SRC_WIFI };

    if (!have_identity) {
        ESP_LOGE(TAG, "MQTT bootstrap: no usable device identity, will retry later");
        m.u.wifi.evt = WIFI_EVT_MQTT_BOOTSTRAP_FAILED;
        app_process_send(&m);
        vTaskDelete(NULL);
        return;
    }

    topic_mqtt topics = {0};
    Agent_IotPrepare(&inf, &topics);
    s_oneM2M_topics = topics;

    my_mqtt_init_t cfg = {0};
    snprintf(cfg.server, sizeof(cfg.server), "%s", AGENT_MQTT_BROKER_HOST);
    cfg.port = AGENT_MQTT_BROKER_PORT;
    cfg.use_tls = false;
    snprintf(cfg.client_id, sizeof(cfg.client_id), "%s", inf.device_id);
    snprintf(cfg.username, sizeof(cfg.username), "%s", inf.device_id);
    snprintf(cfg.password, sizeof(cfg.password), "%s", inf.accessToken);
    snprintf(cfg.topic_sub[0], sizeof(cfg.topic_sub[0]), "%s", topics.Sub_req);
    snprintf(cfg.topic_sub[1], sizeof(cfg.topic_sub[1]), "%s", topics.Sub_Resp);
    cfg.topic_sub_count = 2;

    if (mqtt_ctrl_start(&cfg) == ESP_OK) {
        m.u.wifi.evt = WIFI_EVT_MQTT_BOOTSTRAP_OK;
    } else {
        ESP_LOGE(TAG, "MQTT bootstrap: mqtt_ctrl_start failed");
        m.u.wifi.evt = WIFI_EVT_MQTT_BOOTSTRAP_FAILED;
    }
    app_process_send(&m);
    vTaskDelete(NULL);
}

// Soft-off (charging-only) mode + exit flag
static bool softoffflag = false;
static bool exit_flag = false;
static bool s_region_select_mode = false;
static audio_voice_region_t s_region_idx = AUDIO_VOICE_REGION_NORTH;
static esp_timer_handle_t s_region_timeout_timer = NULL;
static const uint64_t REGION_SELECT_TIMEOUT_US = 10ULL * 1000000ULL;

static const char *region_idx_to_string(audio_voice_region_t region)
{
    switch (region) {
        case AUDIO_VOICE_REGION_CENTRAL: return "central";
        case AUDIO_VOICE_REGION_SOUTH:   return "south";
        case AUDIO_VOICE_REGION_NORTH:
        default:                         return "north";
    }
}

// File "da cai dat giong doc mien X" - phat ngay khi doi + luu giong
static const char *region_confirm_file(audio_voice_region_t region)
{
    switch (region) {
        case AUDIO_VOICE_REGION_CENTRAL: return NO44;
        case AUDIO_VOICE_REGION_SOUTH:   return NO45;
        case AUDIO_VOICE_REGION_NORTH:
        default:                         return NO43;
    }
}

// Timer 10s -> bao process_task tu thoat mode chon mien (giong pattern mqtt_start_delay_cb)
static void region_select_timeout_cb(void *arg)
{
    (void)arg;
    app_msg_t m = { .src = MSG_SRC_REGION_TIMEOUT };
    if (!app_process_send(&m)) {
        ESP_LOGW(TAG, "Region-select timeout queue full, dropping event");
    }
}

static void region_select_timer_arm(void)
{
    if (!s_region_timeout_timer) {
        esp_timer_create_args_t args = {
            .callback = region_select_timeout_cb,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "region_sel_to",
            .skip_unhandled_events = true,
        };
        if (esp_timer_create(&args, &s_region_timeout_timer) != ESP_OK) {
            s_region_timeout_timer = NULL;
        }
    }
    if (s_region_timeout_timer) {
        if (esp_timer_is_active(s_region_timeout_timer)) {
            esp_timer_stop(s_region_timeout_timer);
        }
        esp_timer_start_once(s_region_timeout_timer, REGION_SELECT_TIMEOUT_US);
    }
}

static void region_select_enter(void)
{
    s_region_select_mode = true;
    s_region_idx = Audio_GetVoiceRegion();
    ESP_LOGI(TAG, "Region-select: enter mode (current %s)", region_idx_to_string(s_region_idx));
    Audio_PlayMP3File(NO39);
    region_select_timer_arm();
}

// FUNC nhan tha trong mode: doi giong, ap dung + luu ngay, phat xac nhan
static void region_select_roll(void)
{
    s_region_idx = (audio_voice_region_t)((s_region_idx + 1) % 3);
    Audio_SetVoiceRegion(s_region_idx);
    save_region_to_data_login(region_idx_to_string(s_region_idx));
    ESP_LOGI(TAG, "Region-select: roll -> %s (saved)", region_idx_to_string(s_region_idx));
    Audio_PlayMP3File(region_confirm_file(s_region_idx));
    region_select_timer_arm();
}

// Het timeout 10s khong thao tac: thoat mode, chi phat NO46 (giong da luu o moi lan roll)
static void region_select_exit_timeout(void)
{
    s_region_select_mode = false;
    ESP_LOGI(TAG, "Region-select: timeout, exit mode");
    Audio_PlayMP3File(NO46);
}

// Bam nut khac khi dang trong mode: thoat ngay, khong phat voice thoat (SRS FW10)
static void region_select_abort(void)
{
    if (!s_region_select_mode) return;
    s_region_select_mode = false;
    if (s_region_timeout_timer && esp_timer_is_active(s_region_timeout_timer)) {
        esp_timer_stop(s_region_timeout_timer);
    }
    ESP_LOGI(TAG, "Region-select: aborted by other button");
}

static bool s_history_mode = false;
static esp_timer_handle_t s_history_timeout_timer = NULL;
static const uint64_t HISTORY_TIMEOUT_US = 10ULL * 1000000ULL;

// Khai bao som: voice_task ha co nay khi phat tieng bao mat ket noi.
static bool s_net_led_ok = false; // == false luc boot, khop mau do mac dinh

typedef enum {
    VOICE_CMD_HIST_ANNOUNCE = 0, // doc noi dung tai vi tri lich su hien tai
                                 // (vi tri da duoc process_task dich san bang
                                 //  transaction_history_begin/_move)
    VOICE_CMD_STATUS,         // nut nguon an tha: tin hieu mang + % pin
    VOICE_CMD_FILE,           // mot file thong bao don le (ringbtn, NO21/22, NO31...)
} voice_cmd_t;

typedef struct {
    voice_cmd_t cmd;
    uint32_t    epoch;
    const char *file;    // VOICE_CMD_FILE / VOICE_CMD_STATUS: luon la string literal
    const char *file2;   // VOICE_CMD_FILE: file thu 2 phat NGAY sau file, cung
                          // mot muc hang doi (vi du "bip" + "da toi da/toi
                          // thieu") - de hai tieng nay khong bao gio bi tach
                          // roi hay mat rieng le khi hang doi day. NULL neu chi
                          // phat mot file.
    int         battery; // VOICE_CMD_STATUS: % pin doc tai thoi diem bam nut
    bool        net_down_on_start; // VOICE_CMD_FILE: ha LED ve do DUNG LUC file
                          // nay bat dau keu, khong phai luc xep hang - de den
                          // va tieng bao that bai doi trang thai cung mot luc.
} voice_msg_t;

#define VOICE_Q_LEN 24

static QueueHandle_t s_voice_q = NULL;
static volatile uint32_t s_voice_epoch = 0;

static volatile uint32_t s_status_epoch_mark = UINT32_MAX;
static volatile uint32_t s_hist_epoch_mark  = UINT32_MAX;


#define HISTORY_GUARD_MAX_MS 8000

static volatile uint32_t s_hist_busy_ms = 0;


static inline uint32_t voice_now_ms(void)
{
    uint32_t ms = (uint32_t)(esp_timer_get_time() / 1000);
    return ms ? ms : 1;   // 0 danh rieng cho "khong co gi dang phat"
}

static void voice_abort_all(audio_preempt_mode_t mode)
{
    s_voice_epoch++;
    if (s_voice_q) {
        xQueueReset(s_voice_q);
    }
    audio_player_preempt_normal(mode);
}

static void voice_post_msg(const voice_msg_t *msg)
{
    if (!s_voice_q || xQueueSend(s_voice_q, msg, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Voice queue full, dropping cmd=%d", (int)msg->cmd);
    }
}

// Xep mot file thong bao don le vao worker (khong block process_task).
static void voice_post_file(const char *file)
{
    voice_msg_t msg = { .cmd = VOICE_CMD_FILE, .epoch = s_voice_epoch,
                        .file = file, .file2 = NULL, .battery = 0,
                        .net_down_on_start = false };
    voice_post_msg(&msg);
}

// Nhu voice_post_file() nhung ha LED ve do ngay truoc khi file bat dau keu.
static void voice_post_file_net_down(const char *file)
{
    voice_msg_t msg = { .cmd = VOICE_CMD_FILE, .epoch = s_voice_epoch,
                        .file = file, .file2 = NULL, .battery = 0,
                        .net_down_on_start = true };
    voice_post_msg(&msg);
}

static void voice_post_file2(const char *file1, const char *file2)
{
    voice_msg_t msg = { .cmd = VOICE_CMD_FILE, .epoch = s_voice_epoch,
                        .file = file1, .file2 = file2, .battery = 0 };
    voice_post_msg(&msg);
}

static void button_low_battery_reminder(sb_btn_evt_type_t type)
{
    // Cam sac la thoi nhac, ke ca khi chua thuc su vao dong (s_charging false)
    if (battery_is_charging() || battery_is_vbus_plugged() ||
        (type != SB_BTN_EVT_SINGLE && type != SB_BTN_EVT_LONG)) {
        return;
    }
    int pct = battery_get_percent();
    if (pct > 0 && pct <= BATTERY_LOW_PCT) {
        voice_post_file(pct <= BATTERY_CRITICAL_PCT ? NO30 : NO23);
    }
}

static void history_timeout_cb(void *arg)
{
    (void)arg;
    app_msg_t m = { .src = MSG_SRC_HISTORY_TIMEOUT };
    if (!app_process_send(&m)) {
        ESP_LOGW(TAG, "History timeout queue full, dropping event");
    }
}

static void history_timer_arm(void)
{
    if (!s_history_timeout_timer) {
        esp_timer_create_args_t args = {
            .callback = history_timeout_cb,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "hist_to",
            .skip_unhandled_events = true,
        };
        if (esp_timer_create(&args, &s_history_timeout_timer) != ESP_OK) {
            s_history_timeout_timer = NULL;
        }
    }
    if (s_history_timeout_timer) {
        if (esp_timer_is_active(s_history_timeout_timer)) {
            esp_timer_stop(s_history_timeout_timer);
        }
        esp_timer_start_once(s_history_timeout_timer, HISTORY_TIMEOUT_US);
    }
}

static void history_timer_stop(void)
{
    if (s_history_timeout_timer && esp_timer_is_active(s_history_timeout_timer)) {
        esp_timer_stop(s_history_timeout_timer);
    }
}

#define HISTORY_BURST_WINDOW_MS 3000
#define HISTORY_BURST_RETRY_MS   200
static esp_timer_handle_t s_hist_burst_timer = NULL;

static void history_burst_cb(void *arg)
{
    (void)arg;
    app_msg_t m = { .src = MSG_SRC_HISTORY_BURST };
    if (!app_process_send(&m)) {
        ESP_LOGW(TAG, "History burst queue full, dropping event");
    }
}

static void history_burst_arm_ms(uint32_t delay_ms)
{
    if (!s_hist_burst_timer) {
        esp_timer_create_args_t args = {
            .callback = history_burst_cb,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "hist_burst",
            .skip_unhandled_events = true,
        };
        if (esp_timer_create(&args, &s_hist_burst_timer) != ESP_OK) {
            s_hist_burst_timer = NULL;
            return;
        }
    }
    if (esp_timer_is_active(s_hist_burst_timer)) {
        esp_timer_stop(s_hist_burst_timer);
    }
    esp_timer_start_once(s_hist_burst_timer, (uint64_t)delay_ms * 1000ULL);
}

static inline void history_burst_arm(void)
{
    history_burst_arm_ms(HISTORY_BURST_WINDOW_MS);
}

static void history_burst_cancel(void)
{
    if (s_hist_burst_timer && esp_timer_is_active(s_hist_burst_timer)) {
        esp_timer_stop(s_hist_burst_timer);
    }
}


static void history_post(voice_cmd_t cmd)
{
    history_timer_stop();
    s_hist_busy_ms = voice_now_ms();
    voice_msg_t msg = { .cmd = cmd, .epoch = s_voice_epoch,
                        .file = NULL, .battery = 0 };
    voice_post_msg(&msg);
}

static void voice_task(void *arg)
{
    (void)arg;
    voice_msg_t msg;

    ESP_LOGI(TAG, "Voice task started");
    while (1) {
        if (xQueueReceive(s_voice_q, &msg, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        // Da doi chuc nang trong luc lenh nay cho: bo, khong phat gi ca.
        if (msg.epoch != s_voice_epoch) {
            ESP_LOGI(TAG, "Voice: bo lenh cu cmd=%d (epoch %u != %u)",
                     (int)msg.cmd, (unsigned)msg.epoch, (unsigned)s_voice_epoch);
            continue;
        }
        switch (msg.cmd) {
            case VOICE_CMD_HIST_ANNOUNCE:
                transaction_history_announce();

                if (msg.epoch == s_voice_epoch) {
                    s_hist_busy_ms = 0;
                }
                break;
            case VOICE_CMD_STATUS:
                // SRS Tingpay_FW11/FW12: "Tin hieu mang" + muc + "Pin con %pin"
                if (msg.file) {
                    Audio_PlayMP3NetworkStatusAndBattery(msg.file, msg.battery);
                }
                continue; // khong lien quan che do lich su -> khong arm timeout
            case VOICE_CMD_FILE:
                if (msg.net_down_on_start) {
                    led_task_post(LED_EVT_NET_DOWN);
                    s_net_led_ok = false;
                }
                if (msg.file) {
                    Audio_PlayMP3File(msg.file);
                }
                if (msg.file2 && msg.epoch == s_voice_epoch) {
                    Audio_PlayMP3File(msg.file2);
                }
                continue;
            default:
                continue;
        }
        app_msg_t m = { .src = MSG_SRC_HISTORY_REARM };
        if (!app_process_send(&m)) {
            ESP_LOGW(TAG, "History rearm queue full, dropping event");
        }
    }
}

// FUNC nhan tha ngoai mode: phat giao dich moi nhat; co giao dich thi vao mode
static void history_enter(void)
{
    history_burst_cancel();
    if (s_hist_epoch_mark != s_voice_epoch) {
        voice_abort_all(AUDIO_PREEMPT_SOFT);
    }
    s_hist_epoch_mark = s_voice_epoch;
    button_low_battery_reminder(SB_BTN_EVT_SINGLE);
    bool has_transaction = (transaction_history_begin() > 0);

    s_history_mode = has_transaction; // khong co giao dich: chi phat No12 (SRS FW05 buoc 3b)
    history_post(VOICE_CMD_HIST_ANNOUNCE);
}

// Thoat mode im lang: het timeout / bam nut khac / co giao dich moi
static void history_exit(const char *reason)
{
    if (!s_history_mode) return;
    s_history_mode = false;
    history_timer_stop();
    // Bo luon lan doc dang cho cuoi cua so gom phim: da thoat mode thi khong
    // duoc doc them giao dich nao nua.
    history_burst_cancel();
    s_hist_busy_ms = 0;   // thoat mode -> mo khoa FUNC ngay
    voice_abort_all(AUDIO_PREEMPT_SOFT);
    transaction_history_stop();
    ESP_LOGI(TAG, "History: exit mode (%s)", reason);
}

// Goi tu agent.c ngay truoc khi xep ban tin giao dich moi vao hang doi phat.
void app_process_history_abort(void)
{
    // Tat che do nghe lai truoc (no-op neu khong o trong che do).
    history_exit("new transaction");
    voice_abort_all(AUDIO_PREEMPT_NOW);
}

static bool s_had_app_session = false;   // da tung ket noi MQTT thanh cong

// SRS 4.3 "24/7 khong can nguoi dung reset": Wi-Fi khong rot thi khong co
// WIFI_EVT_CONNECTED de chay lai bootstrap, nen tu dem va dung lai phien MQTT.
#define MQTT_FAIL_REBOOTSTRAP_AT 5
static uint8_t s_mqtt_fail_streak = 0;
static bool s_offline_announced = false; // da phat NO31, doi den khi ket noi lai
static bool s_announce_reconnect = true; // duoc phep phat tieng khi ket noi lai
static bool s_net_voice_pending = true;
static int8_t s_last_good_rssi = -50;
static esp_timer_handle_t s_offline_timer = NULL;
static const uint64_t OFFLINE_ANNOUNCE_US = 45ULL * 1000000ULL;
static const uint64_t OFFLINE_ANNOUNCE_MIN_US = 1ULL * 1000000ULL;

/* Khai bao som: offline_timer_start() can biet co dang trong phien pair khong */
static bool s_pairing_link_active = false; // dang trong cua so 180s cho lien ket
static bool s_pairing_link_failed = false; // da het gio/that bai -> chan auto-retry
static bool s_pairing_link_boot = false;   // phien cho lien ket sinh tu luc khoi dong

bool app_process_take_reconnect_announce(void)
{
    bool announce = s_announce_reconnect;
    s_announce_reconnect = false;
    return announce;
}
void app_process_post_voice_file(const char *file)
{
    voice_post_file(file);
}

static void offline_timer_cb(void *arg)
{
    (void)arg;
    app_msg_t m = { .src = MSG_SRC_WIFI };
    m.u.wifi.evt = WIFI_EVT_OFFLINE_TIMEOUT;
    if (!app_process_send(&m)) {
        ESP_LOGW(TAG, "Offline timeout queue full, dropping event");
    }
}

#define MQTT_KEEPALIVE_ELAPSED_MS 30000

static void offline_timer_start(uint32_t already_offline_ms)
{

    if (!s_had_app_session || s_offline_announced || OTA_Https_IsRunning()) return;
    /* Mot phien pair chi duoc co MOT tieng ket cuc: NO7 hoac NO8.
     *  - s_pairing_link_active: dang trong phien, chua co ket cuc.
     *  - s_pairing_link_failed : da phat NO8 roi, dang cho nguoi dung bam (+).
     * Ca hai deu khong duoc phat NO31 chong len (cac co nay duoc xoa o
     * pairing_link_timer_start() / app_process_pairing_link_succeeded()). */
    if (s_pairing_link_active || s_pairing_link_failed) {
        ESP_LOGI(TAG, "Offline: phien pair dang chay/da bao that bai -> bo qua NO31");
        return;
    }

    s_announce_reconnect = false;
    s_net_voice_pending = false;
    if (!s_offline_timer) {
        esp_timer_create_args_t args = {
            .callback = offline_timer_cb,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "offline_to",
            .skip_unhandled_events = true,
        };
        if (esp_timer_create(&args, &s_offline_timer) != ESP_OK) {
            s_offline_timer = NULL;
            return;
        }
    }
    if (!esp_timer_is_active(s_offline_timer)) {
        uint64_t elapsed_us = (uint64_t)already_offline_ms * 1000ULL;
        uint64_t remain_us  = (elapsed_us >= OFFLINE_ANNOUNCE_US)
                            ? OFFLINE_ANNOUNCE_MIN_US
                            : (OFFLINE_ANNOUNCE_US - elapsed_us);
        if (remain_us < OFFLINE_ANNOUNCE_MIN_US) {
            remain_us = OFFLINE_ANNOUNCE_MIN_US;
        }
        ESP_LOGI(TAG, "Offline: announce window %u ms (da mat ket noi ~%u ms truoc khi phat hien)",
                 (unsigned)(remain_us / 1000), (unsigned)already_offline_ms);
        esp_timer_start_once(s_offline_timer, remain_us);
    }
}

static void offline_timer_stop(void)
{
    if (s_offline_timer && esp_timer_is_active(s_offline_timer)) {
        esp_timer_stop(s_offline_timer);
    }
}

/* Mat han Wi-Fi luc dang chay (vd tat hotspot): cho 180s nhu cua so pair, van
 * khong vao lai duoc thi bao NO6 "Khong ket noi duoc mang" dung MOT lan. */
static esp_timer_handle_t s_wifi_down_timer = NULL;
static bool s_wifi_down_announced = false;
static const uint64_t WIFI_DOWN_TIMEOUT_US = 180ULL * 1000000ULL;

static void wifi_down_timer_cb(void *arg)
{
    (void)arg;
    app_msg_t m = { .src = MSG_SRC_WIFI };
    m.u.wifi.evt = WIFI_EVT_DISCONNECT_TIMEOUT;
    if (!app_process_send(&m)) {
        ESP_LOGW(TAG, "Wi-Fi down timeout queue full, dropping event");
    }
}

static void wifi_down_timer_stop(void)
{
    if (s_wifi_down_timer && esp_timer_is_active(s_wifi_down_timer)) {
        esp_timer_stop(s_wifi_down_timer);
    }
    s_wifi_down_announced = false;
}

static void wifi_down_timer_start(void)
{
    // s_pairing_link_active: dang pair, ket cuc do NO6/NO8 cua phien pair bao
    if (s_wifi_down_announced || s_pairing_link_active ||
        OTA_Https_IsRunning() || Agent_BankConfigInProgress()) {
        return;
    }
    if (!s_wifi_down_timer) {
        esp_timer_create_args_t args = {
            .callback = wifi_down_timer_cb,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "wifi_down_to",
            .skip_unhandled_events = true,
        };
        if (esp_timer_create(&args, &s_wifi_down_timer) != ESP_OK) {
            s_wifi_down_timer = NULL;
            return;
        }
    }
    // Khong arm lai neu dang chay: WIFI_EVT_DISCONNECTED ban lien tuc theo vong
    // retry cua wifi_service, restart moi lan thi dong ho khong bao gio het gio.
    if (!esp_timer_is_active(s_wifi_down_timer)) {
        ESP_LOGI(TAG, "Wi-Fi down: dem 180s truoc khi bao NO6");
        esp_timer_start_once(s_wifi_down_timer, WIFI_DOWN_TIMEOUT_US);
    }
}

static esp_timer_handle_t s_pairing_link_timer = NULL;
// SRS 3.1.1: cho phan hoi lien ket tu he thong toi da 180s
static const uint64_t PAIRING_LINK_TIMEOUT_US = 180ULL * 1000000ULL;

static void pairing_link_timer_cb(void *arg)
{
    (void)arg;
    app_msg_t m = { .src = MSG_SRC_WIFI };
    m.u.wifi.evt = WIFI_EVT_PAIRING_LINK_TIMEOUT;
    if (!app_process_send(&m)) {
        ESP_LOGW(TAG, "Pairing-link timeout queue full, dropping event");
    }
}

static void pairing_link_timer_stop(void)
{
    if (s_pairing_link_timer && esp_timer_is_active(s_pairing_link_timer)) {
        esp_timer_stop(s_pairing_link_timer);
    }
    s_pairing_link_active = false;
    s_pairing_link_boot = false;
}

/* from_boot = true: phien cho lien ket sinh ra o luong khoi dong lai / noi lai
 * mang, khong phai do nguoi dung bam (+). Het gio thi chi bao NO8 roi thoi -
 * xem pairing_session_fail(). */
static void pairing_link_timer_start(bool from_boot)
{
    s_pairing_link_failed = false;
    s_pairing_link_boot = from_boot;
    if (!s_pairing_link_timer) {
        esp_timer_create_args_t args = {
            .callback = pairing_link_timer_cb,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "pair_link_to",
            .skip_unhandled_events = true,
        };
        if (esp_timer_create(&args, &s_pairing_link_timer) != ESP_OK) {
            s_pairing_link_timer = NULL;
            return;
        }
    }
    if (esp_timer_is_active(s_pairing_link_timer)) {
        esp_timer_stop(s_pairing_link_timer);
    }
    // Reset han wifi_down_timer (huy timer con dem do + mo lai
    // s_wifi_down_announced) truoc khi vao phien pair moi: lan pair truoc (neu
    // fail) da tu bao NO6 va tu dong s_wifi_down_announced=true roi (xem
    // WIFI_EVT_CONNECTFAIL_TIMEOUT), nen o day an toan de mo lai quyen bao cho
    // lan nay - neu no cung fail, no duoc bao NO6 rieng cua no, khong phai
    // "bao ho" bang wifi_down_timer con sot lai tu lan truoc.
    wifi_down_timer_stop();
    s_pairing_link_active = true;
    esp_timer_start_once(s_pairing_link_timer, PAIRING_LINK_TIMEOUT_US);
}

static void pairing_link_timer_start_boot(void)
{
    if (s_pairing_link_active) {
        return;
    }
    ESP_LOGI(TAG, "State: da bao NO29 -> mo cua so cho lien ket (luong khoi dong)");
    pairing_link_timer_start(true);
}

// (agent) Goi ngay khi ACK "connected" device-status ve toi - xem khai bao day
// du trong app_process.h.
void app_process_pairing_link_succeeded(void)
{
    pairing_link_timer_stop();
    s_pairing_link_failed = false;
}

/* Nhip 2s kiem tra chuoi dang ky oneM2M co bi treo khong (xem
 * Agent_IotRegistrationTick). Chay tu luc MQTT connect den khi dang ky xong. */
static esp_timer_handle_t s_agent_reg_timer = NULL;
static const uint64_t AGENT_REG_TICK_US = 2ULL * 1000000ULL;

static void agent_reg_timer_cb(void *arg)
{
    (void)arg;
    app_msg_t m = { .src = MSG_SRC_WIFI };
    m.u.wifi.evt = WIFI_EVT_AGENT_REG_TICK;
    if (!app_process_send(&m)) {
        ESP_LOGW(TAG, "Agent reg tick queue full, dropping event");
    }
}

static void agent_reg_timer_stop(void)
{
    if (s_agent_reg_timer && esp_timer_is_active(s_agent_reg_timer)) {
        esp_timer_stop(s_agent_reg_timer);
    }
}

static void agent_reg_timer_start(void)
{
    if (!s_agent_reg_timer) {
        esp_timer_create_args_t args = {
            .callback = agent_reg_timer_cb,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "agent_reg_tick",
            .skip_unhandled_events = true,
        };
        if (esp_timer_create(&args, &s_agent_reg_timer) != ESP_OK) {
            s_agent_reg_timer = NULL;
            return;
        }
    }
    if (esp_timer_is_active(s_agent_reg_timer)) {
        esp_timer_stop(s_agent_reg_timer);
    }
    esp_timer_start_periodic(s_agent_reg_timer, AGENT_REG_TICK_US);
}

static void app_state_set_wifi(app_wifi_state_t st);
static void app_state_set_mqtt(app_mqtt_state_t st);

static void pairing_session_fail(const char *reason)
{
    bool first_pair = (g_data_login.resetFactory != 1);
    bool from_boot  = s_pairing_link_boot;

    s_pairing_link_active = false;
    s_pairing_link_boot   = false;
    pairing_link_timer_stop();

    if (from_boot && !first_pair) {
        s_pairing_link_failed = false;
        // Da bao ket cuc roi -> chan NO31 chong len (cua so 45s dang chay hoac
        // se duoc mo lai o lan MQTT disconnected ke tiep). Ca hai co nay duoc
        // xoa khi MQTT connect lai.
        offline_timer_stop();
        s_offline_announced = true;
        ESP_LOGW(TAG, "State: het gio lien ket sau khoi dong (%s) -> bao NO8, giu ket noi va retry ngam",
                 reason);
        voice_post_file(NO8);
        return;
    }

    s_pairing_link_failed = true;
    agent_reg_timer_stop();
    Agent_IotResetRegistration();
    mqtt_ctrl_cancel_delayed_start();
    my_mqtt_end();

    offline_timer_stop();
    s_offline_announced = false;
    app_state_set_mqtt(APP_MQTT_ST_STOPPED);

    // Tieng tang ung dung (NO7/NO8/NO29) chi phat tu lan pair thu 2 tro di
    if (first_pair) {
        // Mang van tot that -> giu Wi-Fi + LED xanh, chi chua vao duoc ung dung
        ESP_LOGI(TAG, "State: lan pair dau that bai (%s) -> tat MQTT, giu Wi-Fi, khong phat NO8",
                 reason);
        return;
    }

    ESP_LOGW(TAG, "State: ghep noi that bai (%s) -> ngat MQTT + Wi-Fi, cho bam (+) pair lai",
             reason);
    wifi_tcp_abort_connection();
    app_state_set_wifi(APP_WIFI_ST_DISCONNECTED);

    /* LED van giu xanh cho toi DUNG LUC NO8 bat dau keu (voice_task ha no) -
     * truoc do mang van con tot that, den do som se lech voi tieng bao. */
    voice_post_file_net_down(NO8);
}



static void factory_combo_timeout_cb(void *arg)
{
    (void)arg;
    app_msg_t m = { .src = MSG_SRC_FACTORY_COMBO_HOLD };
    if (!app_process_send(&m)) {
        ESP_LOGW(TAG, "Factory-reset combo queue full, dropping event");
    }
}

static void factory_confirm_timeout_cb(void *arg)
{
    (void)arg;
    app_msg_t m = { .src = MSG_SRC_FACTORY_CONFIRM_TIMEOUT };
    if (!app_process_send(&m)) {
        ESP_LOGW(TAG, "Factory-reset confirm-timeout queue full, dropping event");
    }
}

static void factory_combo_timer_arm(void)
{
    if (!s_factory_combo_timer) {
        esp_timer_create_args_t args = {
            .callback = factory_combo_timeout_cb,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "fact_combo",
            .skip_unhandled_events = true,
        };
        if (esp_timer_create(&args, &s_factory_combo_timer) != ESP_OK) {
            s_factory_combo_timer = NULL;
            return;
        }
    }
    if (!esp_timer_is_active(s_factory_combo_timer)) {
        esp_timer_start_once(s_factory_combo_timer, FACTORY_COMBO_HOLD_US);
    }
}

static void factory_combo_timer_cancel(void)
{
    if (s_factory_combo_timer && esp_timer_is_active(s_factory_combo_timer)) {
        esp_timer_stop(s_factory_combo_timer);
    }
}

static void factory_confirm_timer_arm(void)
{
    if (!s_factory_confirm_timer) {
        esp_timer_create_args_t args = {
            .callback = factory_confirm_timeout_cb,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "fact_confirm",
            .skip_unhandled_events = true,
        };
        if (esp_timer_create(&args, &s_factory_confirm_timer) != ESP_OK) {
            s_factory_confirm_timer = NULL;
            return;
        }
    }
    if (esp_timer_is_active(s_factory_confirm_timer)) {
        esp_timer_stop(s_factory_confirm_timer);
    }
    esp_timer_start_once(s_factory_confirm_timer, FACTORY_CONFIRM_WAIT_US);
}

static void factory_confirm_timer_cancel(void)
{
    if (s_factory_confirm_timer && esp_timer_is_active(s_factory_confirm_timer)) {
        esp_timer_stop(s_factory_confirm_timer);
    }
}

static void factory_combo_on_press(sb_btn_id_t id)
{
    if (id == SB_BTN_VOLUP) s_volup_held = true;
    else if (id == SB_BTN_FUNC) s_func_held = true;
    else return;

    if (s_volup_held && s_func_held && !s_factory_armed) {
        ESP_LOGI(TAG, "Factory-reset: combo (+ & Func) held, start ~3s timer");
        factory_combo_timer_arm();
    }
}

// Tha 1 trong 2 nut truoc khi du 3s -> huy dem (khong lam gi ca, im lang)
static void factory_combo_on_release(sb_btn_id_t id)
{
    if (id == SB_BTN_VOLUP) s_volup_held = false;
    else if (id == SB_BTN_FUNC) s_func_held = false;
    else return;

    if (!s_factory_armed && !(s_volup_held && s_func_held)) {
        factory_combo_timer_cancel();
    }
}

// Het ~3s va van dang giu ca 2 -> vao ARMED: phat NO13, cho FUNC xac nhan 10s.
// Tu dong thoat cac mode dung nut khac (giong doc / lich su giao dich) de
// tranh chong cheo trang thai.
static void factory_reset_enter_armed(void)
{
    if (!(s_volup_held && s_func_held)) {
        ESP_LOGI(TAG, "Factory-reset: combo released before 3s fired, ignore");
        return;
    }
    ESP_LOGW(TAG, "Factory-reset: combo confirmed -> ARMED, wait FUNC confirm (10s)");
    region_select_abort();
    history_exit("factory reset armed");
    s_factory_armed = true;
    Audio_PlayMP3File(NO13);
    factory_confirm_timer_arm();
}

// Het 10s khong xac nhan -> thoat im lang (SRS: "khong co thao tac thi ket thuc")
static void factory_reset_cancel_timeout(void)
{
    if (!s_factory_armed) return;
    ESP_LOGI(TAG, "Factory-reset: confirm timeout, cancel (silent)");
    s_factory_armed = false;
}

// FUNC an tha trong luc ARMED -> xac nhan: gui bao huy lien ket, don dep du
// lieu, reset_factory(), phat ket qua, reboot. Thanh cong/that bai dua tren
// ket qua ghi cau hinh mac dinh cuc bo (reset_factory()), khong cho phan hoi
// tu server vi SRS khong quy dinh timeout cho buoc nay.
static void factory_reset_confirm_and_execute(void)
{
    ESP_LOGW(TAG, "Factory-reset: confirmed by FUNC, executing...");
    s_factory_armed = false;
    factory_confirm_timer_cancel();

    int unlink_ret = Send_Message_RemoveDecivce();
    int cleanup_ret = Agent_Factory_Cleanup_Files();
    esp_err_t reset_ret = reset_factory();
    ESP_LOGI(TAG, "Factory-reset result: unlink=%d cleanup=%d reset=%s",
             unlink_ret, cleanup_ret, esp_err_to_name(reset_ret));

    audio_player_stop();
    Audio_PlayMP3File(reset_ret == ESP_OK ? NO14 : NO15);

    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
}

static bool s_keys_locked = false;

static bool update_in_progress(void)
{
    return OTA_Https_IsRunning() || Agent_BankConfigInProgress();
}

static void keys_lock_enter(void)
{
    ESP_LOGW(TAG, "Dang cap nhat (OTA/cau hinh bank) -> khoa toan bo phim");

    region_select_abort();

    if (s_history_mode) {
        s_history_mode = false;
        history_timer_stop();
        transaction_history_stop();
        ESP_LOGI(TAG, "History: exit mode (update in progress)");
    }

    factory_combo_timer_cancel();
    factory_confirm_timer_cancel();
    s_volup_held   = false;
    s_func_held    = false;
    s_factory_armed = false;
}

// Cac nguon message sinh ra tu thao tac phim (su kien nut + cac timeout cua
// mode chay bang phim). Ban tin MQTT/pin/Wi-Fi van phai duoc xu ly binh thuong
// trong luc cap nhat, va rieng MQTT con giu con tro da malloc nen tuyet doi
// khong duoc nuot o day.
static bool msg_is_key_driven(msg_src_t src)
{
    switch (src) {
        case MSG_SRC_BTN:
        case MSG_SRC_REGION_TIMEOUT:
        case MSG_SRC_HISTORY_TIMEOUT:
        case MSG_SRC_HISTORY_REARM:
        case MSG_SRC_HISTORY_BURST:
        case MSG_SRC_FACTORY_COMBO_HOLD:
        case MSG_SRC_FACTORY_CONFIRM_TIMEOUT:
            return true;
        default:
            return false;
    }
}

// ===== App-level state machine =====
// app_process la noi DUY NHAT ghi s_app_state; cac module chi post event.
static app_state_t s_app_state = {
    .wifi  = APP_WIFI_ST_IDLE,
    .mqtt  = APP_MQTT_ST_STOPPED,
    .power = APP_PWR_ST_DISCHARGE,
};

const app_state_t *app_state_get(void)
{
    return &s_app_state;
}

static const char *wifi_st_str(app_wifi_state_t s)
{
    switch (s) {
        case APP_WIFI_ST_IDLE:         return "IDLE";
        case APP_WIFI_ST_CONNECTED:    return "CONNECTED";
        case APP_WIFI_ST_DISCONNECTED: return "DISCONNECTED";
        default:                       return "UNKNOWN";
    }
}

static const char *mqtt_st_str(app_mqtt_state_t s)
{
    switch (s) {
        case APP_MQTT_ST_STOPPED:    return "STOPPED";
        case APP_MQTT_ST_WAIT_START: return "WAIT_START";
        case APP_MQTT_ST_RUNNING:    return "RUNNING";
        case APP_MQTT_ST_CONNECTED:  return "CONNECTED";
        default:                     return "UNKNOWN";
    }
}

static const char *power_st_str(app_power_state_t s)
{
    switch (s) {
        case APP_PWR_ST_DISCHARGE: return "DISCHARGE";
        case APP_PWR_ST_CHARGING:  return "CHARGING";
        case APP_PWR_ST_FULL:      return "FULL";
        case APP_PWR_ST_LOW:       return "LOW";
        default:                   return "UNKNOWN";
    }
}

static void app_state_set_wifi(app_wifi_state_t st)
{
    if (st != s_app_state.wifi) {
        ESP_LOGI(TAG, "[SM] wifi: %s -> %s", wifi_st_str(s_app_state.wifi), wifi_st_str(st));
        s_app_state.wifi = st;
    }
}

static void app_state_set_mqtt(app_mqtt_state_t st)
{
    if (st != s_app_state.mqtt) {
        ESP_LOGI(TAG, "[SM] mqtt: %s -> %s", mqtt_st_str(s_app_state.mqtt), mqtt_st_str(st));
        s_app_state.mqtt = st;
    }
}

static void app_state_set_power(app_power_state_t st)
{
    if (st != s_app_state.power) {
        ESP_LOGI(TAG, "[SM] power: %s -> %s", power_st_str(s_app_state.power), power_st_str(st));
        s_app_state.power = st;
    }
}

// ===== Debug helpers =====
static const char *btn_evt_type_to_str(sb_btn_evt_type_t type)
{
    switch (type) {
        case SB_BTN_EVT_PRESS:
            return "PRESS";
        case SB_BTN_EVT_SINGLE:
            return "SINGLE";
        case SB_BTN_EVT_LONG:
            return "LONG";
        case SB_BTN_EVT_RELEASE:
            return "RELEASE";
        default:
            return "UNKNOWN";
    }
}

static const char *pwr_evt_to_str(pwr_evt_t evt)
{
    switch (evt) {
        case PWR_EVT_CHARGING_BEGIN:
            return "CHARGING_BEGIN";
        case PWR_EVT_CHARGING_STOP:
            return "CHARGING_STOP";
        case PWR_EVT_BATTERY_LOW:
            return "BATTERY_LOW";
        case PWR_EVT_BATTERY_CRITICAL:
            return "BATTERY_CRITICAL";
        case PWR_EVT_BATTERY_LOW_POWER_OFF:
            return "BATTERY_LOW_POWER_OFF";
        case PWR_EVT_BATTERY_FULL:
            return "BATTERY_FULL";
        case PWR_EVT_BATTERY_PERCENT_CHANGED:
            return "BATTERY_PERCENT_CHANGED";
        default:
            return "UNKNOWN";
    }
}

static const char *wifi_evt_to_str(app_wifi_evt_t evt)
{
    switch (evt) {
        case WIFI_EVT_DISCONNECT_TIMEOUT:
            return "DISCONNECT_TIMEOUT";
        case WIFI_EVT_CONNECTFAIL_TIMEOUT:
            return "CONNECTFAIL_TIMEOUT";
        case WIFI_EVT_DISCONNECT_POWERDOWN:
            return "DISCONNECT_POWERDOWN";
        case WIFI_EVT_DELAYED_START_MQTT:
            return "DELAYED_START_MQTT";
        case WIFI_EVT_CONNECTED:
            return "CONNECTED";
        case WIFI_EVT_DISCONNECTED:
            return "DISCONNECTED";
        case WIFI_EVT_MQTT_BOOTSTRAP_OK:
            return "MQTT_BOOTSTRAP_OK";
        case WIFI_EVT_MQTT_BOOTSTRAP_FAILED:
            return "MQTT_BOOTSTRAP_FAILED";
        case WIFI_EVT_OFFLINE_TIMEOUT:
            return "OFFLINE_TIMEOUT";
        case WIFI_EVT_PAIRING_LINK_TIMEOUT:
            return "PAIRING_LINK_TIMEOUT";
        case WIFI_EVT_AGENT_REG_TICK:
            return "AGENT_REG_TICK";
        default:
            return "UNKNOWN";
    }
}

// Helpers for building comma-separated audio sequence lists
static inline bool file_exists(const char *path)
{
    if (!path || !path[0]) return false;
    struct stat st;
    return stat(path, &st) == 0;
}

static void seq_append(char *dst, size_t dst_sz, const char *seg)
{
    if (!seg || !seg[0] || !dst || dst_sz == 0) return;
    size_t l = strlen(dst);
    if (l >= dst_sz - 1) return;
    int n = snprintf(dst + l, dst_sz - l, "%s%s", (l > 0 ? "," : ""), seg);
    (void)n;
}

// ===== Public state / queue API =====
void app_process_set_softoff(bool en)
{
    softoffflag = en;
}

bool app_process_softoff(void)
{
    return softoffflag;
}

QueueHandle_t app_process_queue(void)
{
    return s_process_q;
}

bool app_process_send(const app_msg_t *m)
{
    if (!m) {
        return false;
    }
    return process_q_send_normal(m, 0);
}

int exitflag_set(bool mode)
{
    if(softoffflag == true)
    {
        exit_flag = mode;
        return 0;
    }
    else
    {
        return true;
    }
}

// ===== Main process task =====
static void process_task(void *arg)
{
    ESP_LOGI(TAG, "Process task started");
    app_msg_t m;
    char flie_buf[256] = {0};

    while (1) {
        if (xSemaphoreTake(s_process_work_sem, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        /* MQTT (giao dich realtime) luon duoc lay truoc, du xep hang sau: khong
         * bao gio bi ket lai sau mot loat su kien bam nut lien tuc. */
        bool got_msg = (s_process_mqtt_q && xQueueReceive(s_process_mqtt_q, &m, 0) == pdTRUE) ||
                       xQueueReceive(s_process_q, &m, 0) == pdTRUE;
        if (got_msg)
        {
            ESP_LOGI(TAG, "Message received: src=%d", m.src);
            /* DEBUG: heap trend moi 5s, khong phu thuoc drop - de thay heap tut
             * dan TRUOC khi hang doi bat dau day (bo/comment lai sau khi da
             * xac dinh nguyen nhan). */
            {
                static int64_t s_last_heap_log_us = 0;
                int64_t now_us = esp_timer_get_time();
                if (now_us - s_last_heap_log_us > 5000000) {
                    s_last_heap_log_us = now_us;
                    ap_log_heap("process_task:tick");
                }
            }
            // Poweroffwait: LED already forced off by poweroff() via LED_EVT_POWEROFF_WAIT
            // Dang trong trinh tu tat nguon -> khoa moi su kien nut, khong cho
            // lan nhan giu thu hai kich hoat lai luong tat may.
            if (PoweroffwaitFlag() && m.src == MSG_SRC_BTN) {
                ESP_LOGI(TAG, "Dang tat nguon: bo qua su kien nut (id=%d type=%s)",
                         m.u.btn.id, btn_evt_type_to_str(m.u.btn.type));
                continue;
            }
            if(factory_core_is_active()){
                //factory mode
                ESP_LOGI(TAG, "State: factory mode");
                if (m.src == MSG_SRC_BTN && (m.u.btn.type == SB_BTN_EVT_PRESS || m.u.btn.type == SB_BTN_EVT_RELEASE)) {
                    //ESP_LOGI(TAG, "Factory button event: id=%d type=%s", m.u.btn.id, btn_evt_type_to_str(m.u.btn.type));

                    int btn_state = (m.u.btn.type == SB_BTN_EVT_PRESS) ? 1 : 0;
                    factory_at_btn_hook(m.u.btn.id, btn_state);

                } else if (m.src == MSG_SRC_BTN && m.u.btn.id == SB_BTN_POWER && m.u.btn.type == SB_BTN_EVT_LONG){
                    ESP_LOGI(TAG, "Factory long power press -> shutdown prompt");
                    while(1){
                        vTaskDelay(1000 / portTICK_PERIOD_MS);
                    }
               
                } else if(m.src == MSG_SRC_POWER && m.u.power.evt == PWR_EVT_BATTERY_LOW){
                    ESP_LOGI(TAG, "Factory power event: %s", pwr_evt_to_str(m.u.power.evt));
                    while(1){
                        vTaskDelay(1000 / portTICK_PERIOD_MS);
                    }
                }
                continue;
            }
            if(softoffflag) {
                ESP_LOGI(TAG, "State: soft-off mode");
                state_off = 1;
                if (m.src == MSG_SRC_POWER) {
                    ESP_LOGI(TAG, "Soft-off power event: %s value=%d", pwr_evt_to_str(m.u.power.evt), m.u.power.value);
                    switch (m.u.power.evt) {
                        case PWR_EVT_CHARGING_BEGIN:
                            ESP_LOGI(TAG, "Soft-off transition: CHARGING_BEGIN");
                            led_task_post(LED_EVT_CHARGE_BEGIN);
                            break;
                        case PWR_EVT_CHARGING_STOP:
                            ESP_LOGI(TAG, "Soft-off transition: CHARGING_STOP");
                            led_task_post(LED_EVT_CHARGE_STOP);
                            break;
                        case PWR_EVT_BATTERY_LOW:
                            ESP_LOGI(TAG, "Soft-off transition: BATTERY_LOW");
                            break;
                        case PWR_EVT_BATTERY_CRITICAL:
                            ESP_LOGI(TAG, "Soft-off transition: BATTERY_CRITICAL");
                            break;
                        case PWR_EVT_BATTERY_FULL:
                            ESP_LOGI(TAG, "Soft-off transition: BATTERY_FULL");
                            led_task_post(LED_EVT_CHARGE_FULL);
                            break;
                        case PWR_EVT_BATTERY_PERCENT_CHANGED:

                            break;
                        default:
                            ESP_LOGI(TAG, "Soft-off power event ignored: %d", m.u.power.evt);
                            state_off =0;
                            break;
                    }
                } else if(m.src == MSG_SRC_BTN && m.u.btn.id == SB_BTN_POWER && m.u.btn.type == SB_BTN_EVT_LONG){
                    // Exit soft-off: restart with RESTART flag so the next
                    // boot skips the soft-off branch and keys work again.
                    ESP_LOGI(TAG, "Soft-off exit requested by long power press");
                    appSetPoweroffFlag(POWER_OFF_FLAG_RESTART);
                    vTaskDelay(200 / portTICK_PERIOD_MS);
                    esp_restart();
                    
                }
                continue;
                // Software shutdown only deals with LED
            }
            bool locked_now = update_in_progress();
            if (locked_now != s_keys_locked) {
                s_keys_locked = locked_now;
                if (locked_now) {
                    keys_lock_enter();
                } else {
                    ESP_LOGI(TAG, "Cap nhat ket thuc -> mo khoa phim");
                }
            }
            if (locked_now && msg_is_key_driven(m.src)) {
                if (m.src == MSG_SRC_BTN) {
                    ESP_LOGI(TAG, "Dang cap nhat: bo qua su kien nut (id=%d type=%s)",
                             m.u.btn.id, btn_evt_type_to_str(m.u.btn.type));
                } else {
                    ESP_LOGI(TAG, "Dang cap nhat: bo qua su kien phim src=%d", m.src);
                }
                continue;
            }

            if (m.src == MSG_SRC_BTN) {
                ESP_LOGI(TAG, "Button event: id=%d type=%s gpio=%d", m.u.btn.id, btn_evt_type_to_str(m.u.btn.type), m.u.btn.gpio);

                // SRS FW08: theo doi PRESS/RELEASE cua (+) va FUNC de phat hien
                // to hop giu ~3s (phai chay TRUOC moi logic khac, uu tien cao nhat)
                if (m.u.btn.type == SB_BTN_EVT_PRESS &&
                    (m.u.btn.id == SB_BTN_VOLUP || m.u.btn.id == SB_BTN_FUNC)) {
                    factory_combo_on_press(m.u.btn.id);
                } else if (m.u.btn.type == SB_BTN_EVT_RELEASE &&
                           (m.u.btn.id == SB_BTN_VOLUP || m.u.btn.id == SB_BTN_FUNC)) {
                    factory_combo_on_release(m.u.btn.id);
                }

                // Dang cho xac nhan reset factory: CHI FUNC an tha duoc xu ly
                // (xac nhan), moi nut/su kien khac deu bi khoa (SRS FW08)
                if (s_factory_armed) {
                    if (m.u.btn.id == SB_BTN_FUNC && m.u.btn.type == SB_BTN_EVT_SINGLE) {
                        factory_reset_confirm_and_execute();
                    } else {
                        ESP_LOGI(TAG, "Factory-reset ARMED: button ignored (id=%d type=%s)",
                                 m.u.btn.id, btn_evt_type_to_str(m.u.btn.type));
                    }
                    continue;
                }
                if (s_volup_held && s_func_held &&
                    (m.u.btn.id == SB_BTN_VOLUP || m.u.btn.id == SB_BTN_FUNC) &&
                    (m.u.btn.type == SB_BTN_EVT_SINGLE || m.u.btn.type == SB_BTN_EVT_LONG)) {
                    ESP_LOGI(TAG, "Factory-reset: swallow %s id=%d while combo held",
                             btn_evt_type_to_str(m.u.btn.type), m.u.btn.id);
                    continue;
                }

                // SRS FW10: dang cai dat giong doc ma bam nut khac (khong phai FUNC)
                // -> thoat mode ngay, khong phat voice thoat; nut van chay binh thuong
                if (s_region_select_mode && m.u.btn.id != SB_BTN_FUNC &&
                    (m.u.btn.type == SB_BTN_EVT_SINGLE || m.u.btn.type == SB_BTN_EVT_LONG)) {
                    region_select_abort();
                }
                // SRS Tingpay_FW05: dang nghe lai lich su ma bam nut ngoai bo phim cua mode
                // (FUNC/+/- nhan tha) -> thoat mode im lang; nut van chay binh thuong
                if (s_history_mode) {
                    bool in_mode_key = (m.u.btn.type == SB_BTN_EVT_SINGLE) &&
                                       (m.u.btn.id == SB_BTN_FUNC ||
                                        m.u.btn.id == SB_BTN_VOLUP ||
                                        m.u.btn.id == SB_BTN_VOLDOWN);
                    if (!in_mode_key &&
                        (m.u.btn.type == SB_BTN_EVT_SINGLE || m.u.btn.type == SB_BTN_EVT_LONG)) {
                        history_exit("other button");
                    }
                }
                if (m.u.btn.id == SB_BTN_VOLUP || m.u.btn.id == SB_BTN_VOLDOWN) {
                    button_low_battery_reminder(m.u.btn.type);
                }

                // Volume control and button tips
                if (m.u.btn.id == SB_BTN_VOLUP ) {
                    if(m.u.btn.type == SB_BTN_EVT_SINGLE) {
                        if (s_history_mode) {
                            ESP_LOGI(TAG, "State: VOLUP single -> history newer");
                            transaction_history_move(+1);
                            history_timer_stop();   // dang thao tac -> chua dem 10s
                            history_burst_arm();
                            continue;
                        }
                        ESP_LOGI(TAG, "State: VOLUP single -> increase volume");
                        int volume = volume_get();
                        volume_apply_save(volume + VOLUME_STEP);
                        int new_volume = volume_get();
                        play_volume_level_prompt(new_volume);
                        ESP_LOGI(TAG, "Volume increased to %d", new_volume);
                        if (volume >= VOLUME_MAX) {
                            ESP_LOGI(TAG, "Volume already at maximum level");
                            // Da toi da: chi phat cau thoai, khong kem tieng "bip".
                            voice_post_file(NO21);
                        } else {
                            voice_post_file("ringbtn.mp3");
                        }
                        save_volume_to_data_login(new_volume);
                    }

                    else if (m.u.btn.type == SB_BTN_EVT_LONG && g_data_login.resetFactory == 0) {
                        if (wifi_tcp_is_provisioning())
                        {
                            ESP_LOGI(TAG, "State: VOLUP long ignored (already in Wi-Fi provisioning mode)");
                        }
                        else if(g_data_login.resetFactory == 0)
                        {
                            ESP_LOGI(TAG, "State: VOLUP long -> enter Wi-Fi provisioning");
                            offline_timer_stop();
                            s_offline_announced = false;
                            s_announce_reconnect = true;
                            s_net_voice_pending = true;
                            mqtt_ctrl_cancel_delayed_start();
                            my_mqtt_end();
                            led_task_post(LED_EVT_NET_DOWN);
                            s_net_led_ok = false;
                            app_state_set_wifi(APP_WIFI_ST_DISCONNECTED);
                            app_state_set_mqtt(APP_MQTT_ST_STOPPED);
                            pairing_link_timer_start(false);
                            ESP_LOGI(TAG, "Wi-Fi state before start: ready=%d provisioning=%d connected=%d",
                                    wifi_tcp_is_ready(), wifi_tcp_is_provisioning(), wifi_tcp_is_connected());
                            voice_post_file(NO33);

                            ESP_LOGI(TAG, "Requesting WiFi/TCP provisioning...");
                            esp_err_t wifi_err = wifi_tcp_start_provisioning();
                            if (wifi_err != ESP_OK) {
                                ESP_LOGE(TAG, "Cannot start WiFi/TCP provisioning: %s",
                                esp_err_to_name(wifi_err));
                            }
                            lp_flow_init(false);
                        }
                        else
                        {
                            ESP_LOGI(TAG, "already have wifi on datalogin !");
                        }
                    }
                    else if (m.u.btn.type == SB_BTN_EVT_LONG) {
                        ESP_LOGI(TAG, "State: VOLUP long ignored (device already provisioned; "
                                 "factory reset required before Wi-Fi can be reconfigured)");
                    }
                }
                else if (m.u.btn.id == SB_BTN_VOLDOWN) {
                    if(m.u.btn.type == SB_BTN_EVT_SINGLE) {
                        if (s_history_mode) {
                            // SRS Tingpay_FW05: (-) trong mode lich su -> giao dich cu hon
                            ESP_LOGI(TAG, "State: VOLDOWN single -> history older");
                            // Dich vi tri DONG BO o day: moi lan bam luon tinh
                            // dung mot giao dich, ke ca khi bam nhanh lien tiep.
                            transaction_history_move(-1);
                            history_timer_stop();   // dang thao tac -> chua dem 10s
                            history_burst_arm();
                            continue;
                        }
                        ESP_LOGI(TAG, "State: VOLDOWN single -> decrease volume");
                        int volume = volume_get();
                        // Nhu VOLUP: doi am luong ngay, chi tieng "bip" di qua worker.
                        volume_apply_save(volume - VOLUME_STEP);
                        int new_volume = volume_get();
                        play_volume_level_prompt(new_volume);
                        
                        ESP_LOGI(TAG, "Volume decreased to %d", new_volume);
                        if (volume <= VOLUME_MIN) {

                            ESP_LOGI(TAG, "Volume already at minimum level");
                            // Da toi thieu: chi phat cau thoai, khong kem tieng "bip".
                            voice_post_file(NO22);
                        } else {
                            voice_post_file("ringbtn.mp3");
                        }
                        save_volume_to_data_login(new_volume);
                    }
                    else if(m.u.btn.type == SB_BTN_EVT_LONG){
                        ESP_LOGI(TAG, "State: VOLDOWN long press");
                    }
                }

                else if (m.u.btn.id == SB_BTN_FUNC && m.u.btn.type == SB_BTN_EVT_SINGLE) {
                    if (s_region_select_mode) {
                        ESP_LOGI(TAG, "State: FUNC single -> roll voice region");
                        region_select_roll();
                    } else {
                        // SRS Tingpay_FW05: FUNC nhan tha -> phat giao dich moi nhat va vao
                        // mode nghe lai lich su (bam lai FUNC: bat dau lai tu dau).
                        //
                        // Bam FUNC lien tuc gio XEP HANG TUAN TU (khong con bo
                        // qua) - xem giai thich o s_hist_epoch_mark va guard ben
                        // trong history_enter().
                        ESP_LOGI(TAG, "State: FUNC single -> transaction history");
                        history_enter();
                    }
                }

                else if (m.u.btn.id == SB_BTN_FUNC && m.u.btn.type == SB_BTN_EVT_LONG) {
                    if (s_region_select_mode) {
                        // SRS FW10: da o trong che do cai dat -> block giu FUNC
                        ESP_LOGI(TAG, "State: FUNC long ignored (already in region-select mode)");
                    } else {
                        ESP_LOGI(TAG, "State: FUNC long -> enter voice region select mode");
                        region_select_enter();
                    }
                }

                else if(m.u.btn.id == SB_BTN_POWER && m.u.btn.type == SB_BTN_EVT_SINGLE)
                {
                    int value_battery = battery_refresh_now();
                    int value_battery_voltage = battery_get_mv();
                    int8_t rssi = 0;
                    bool has_signal = (wifi_tcp_get_rssi(&rssi) == ESP_OK);
                    if (has_signal) {
                        s_last_good_rssi = rssi;
                    } else {
                        rssi = s_last_good_rssi;
                    }
                    const char *signal_voice;
                    if (!s_net_led_ok) {
                        signal_voice = NO19; // Khong co tin hieu mang - dong bo voi LED do
                    } else if (rssi >= -67) {
                        signal_voice = NO16; // Tin hieu mang tot
                    } else if (rssi >= -75) {
                        signal_voice = NO17; // Tin hieu mang trung binh
                    } else {
                        signal_voice = NO18; // Tin hieu mang yeu
                    }

                    ESP_LOGI(TAG, "rssi=%d dBm (has_signal=%d led_ok=%d wifi=%s mqtt=%s), battery percent=%d, battery voltage=%d mV",
                             rssi,
                             (int)has_signal,
                             (int)s_net_led_ok,
                             wifi_st_str(s_app_state.wifi),
                             mqtt_st_str(s_app_state.mqtt),
                             value_battery, value_battery_voltage);
                    if (s_status_epoch_mark != s_voice_epoch) {
                        voice_abort_all(AUDIO_PREEMPT_SOFT);
                    }
                    s_status_epoch_mark = s_voice_epoch;
                    button_low_battery_reminder(SB_BTN_EVT_SINGLE);
                    voice_msg_t vm = { .cmd = VOICE_CMD_STATUS, .epoch = s_voice_epoch,
                                       .file = signal_voice, .battery = value_battery };
                    voice_post_msg(&vm);
                }

                else if (m.u.btn.id == SB_BTN_POWER && m.u.btn.type == SB_BTN_EVT_LONG){
                    ESP_LOGI(TAG, "State: POWER long -> shutdown request");
                    // Chot co NGAY, truoc khi phat off.mp3 (dong bo ~3s): moi su
                    // kien nut xep hang trong luc do se bi chan o dau vong lap.
                    if (!power_off_request()) {
                        continue;
                    }
                    voice_abort_all(AUDIO_PREEMPT_NOW);
                    /* "Dang tat thiet bi, hen gap lai" phai phat DONG BO tai day:
                     * ngay sau no la cat nguon, khong duoc giao cho worker. */
                    Audio_PlayMP3File("off.mp3");
                    if(exitflag_set(true)){
                        ESP_LOGI(TAG, "Power OFF: playing shutdown prompt...");
                        poweroff();
                    }
                }

                if ((m.u.btn.id == SB_BTN_FUNC && m.u.btn.type == SB_BTN_EVT_LONG) ||
                    (m.u.btn.id == SB_BTN_FUNC && m.u.btn.type == SB_BTN_EVT_SINGLE &&
                     s_region_select_mode) ||
                    (m.u.btn.id == SB_BTN_POWER && m.u.btn.type == SB_BTN_EVT_LONG)) {
                    button_low_battery_reminder(m.u.btn.type);
                }
            }
            else if (m.src == MSG_SRC_MQTT) {
                if (OTA_Https_IsRunning() || Agent_BankConfigInProgress()) {
                    ESP_LOGI(TAG, "OTA/bank-config in progress: mqtt event ignored");
                    free(m.u.mqtt.topic);
                    free(m.u.mqtt.payload);
                    if (m.u.mqtt.bank_bin) free(m.u.mqtt.bank_bin);
                    if (m.u.mqtt.prefix_sound) free(m.u.mqtt.prefix_sound);
                    continue;
                }
                // Connection tips
                // ESP_LOGI(TAG, "MQTT event: topic=%s payload=%s", m.u.mqtt.topic, m.u.mqtt.payload);
                if (strcmp(m.u.mqtt.topic, "mqtt/event") == 0) {
                    if (strstr(m.u.mqtt.payload, "disconnected")) {
                        ESP_LOGI(TAG, "State: MQTT disconnected");
                        agent_reg_timer_stop();
                        mqtt_ctrl_set_connected(false);
                        if (s_app_state.mqtt != APP_MQTT_ST_STOPPED) {
                            app_state_set_mqtt(APP_MQTT_ST_RUNNING);
                            offline_timer_start(MQTT_KEEPALIVE_ELAPSED_MS);
                            // Hong lien tiep -> dung han client roi chay lai bootstrap
                            // (xin lai dinh danh + dung client moi). Khong phat them
                            // voice nao: SRS 4.2 cam lap lai voice.
                            if (++s_mqtt_fail_streak >= MQTT_FAIL_REBOOTSTRAP_AT) {
                                s_mqtt_fail_streak = 0;
                                ESP_LOGW(TAG, "MQTT hong %d lan lien tiep -> dung client, chay lai bootstrap",
                                         MQTT_FAIL_REBOOTSTRAP_AT);
                                my_mqtt_end();
                                app_state_set_mqtt(APP_MQTT_ST_STOPPED);
                                mqtt_ctrl_schedule_delayed_start();
                            }
                        }
                    }
                    else if (strstr(m.u.mqtt.payload, "connected"))
                    {
                        ESP_LOGI(TAG, "State: MQTT connected");

                        mqtt_ctrl_set_connected(true);
                        app_state_set_mqtt(APP_MQTT_ST_CONNECTED);
                        // led_task_post(LED_EVT_APP_CONNECTED);
                        s_net_led_ok = true; // LED_EVT_APP_CONNECTED -> xanh; xem khai bao s_net_led_ok
                        offline_timer_stop();
                        s_had_app_session = true;
                        s_mqtt_fail_streak = 0;
                        s_offline_announced = false;
                        if (s_net_voice_pending) {
                            s_net_voice_pending = false;
                            if (g_data_login.resetFactory == 1) {
                                ESP_LOGI(TAG, "State: MQTT-only recovery after NO31 -> NO5+NO29");
                                voice_post_file2(NO5, NO29);
                                pairing_link_timer_start_boot();
                            } else {
                                ESP_LOGI(TAG, "State: MQTT-only recovery after NO31 -> NO5");
                                voice_post_file(NO5);
                            }
                        }
                        // Transport da connect toi broker -> bat dau handshake dang ky oneM2M (AE-create)
                        Agent_IotEnqueueCreateAe();
                        agent_reg_timer_start();
                    }
                }
                else if (s_oneM2M_topics.Sub_req[0] != '\0' &&
                         (strcmp(m.u.mqtt.topic, s_oneM2M_topics.Sub_req) == 0 ||
                          strcmp(m.u.mqtt.topic, s_oneM2M_topics.Sub_Resp) == 0)) {
                    Agent_HandleOneM2MMessage(m.u.mqtt.payload);
                    Agent_IotProcessRegistration();
                }
                else {
                    mqtt_message_raw(NULL, m.u.mqtt.payload, NULL);
                }
                free(m.u.mqtt.topic);
                free(m.u.mqtt.payload);
                if (m.u.mqtt.bank_bin) free(m.u.mqtt.bank_bin);
                if (m.u.mqtt.prefix_sound) free(m.u.mqtt.prefix_sound);
            }

            else if (m.src == MSG_SRC_POWER) {
                ESP_LOGI(TAG, "Power event: %s value=%d", pwr_evt_to_str(m.u.power.evt), m.u.power.value);
                switch (m.u.power.evt) {
                    // SRS 4.2: while powered on the LED never reflects battery or
                    // charging state (voice only), so no LED events are posted here.
                    case PWR_EVT_CHARGING_BEGIN:
                        ESP_LOGI(TAG, "State: charging begin");
                        app_state_set_power(APP_PWR_ST_CHARGING);
                        // Dang OTA/cap nhat cau hinh: rut-cam sac khong duoc chen tieng
                        if (update_in_progress()) {
                            ESP_LOGI(TAG, "State: dang cap nhat -> bo qua tieng NO24/NO25");
                            break;
                        }
                        /* Khong tu phat NO25 o day du pin dang 100%: cam sac luc
                         * day se co PWR_EVT_BATTERY_FULL ngay sau, phat o ca hai
                         * cho thi NO25 keu 2 lan lien tiep. */
                        Audio_PlayMP3File(NO24); // Pin dang sac
                        break;
                    case PWR_EVT_CHARGING_STOP:
                        ESP_LOGI(TAG, "State: charging stop");
                        app_state_set_power(APP_PWR_ST_DISCHARGE);
                        break;
                    case PWR_EVT_BATTERY_LOW:
                        ESP_LOGI(TAG, "State: battery low -> phat NO23 mot lan");
                        app_state_set_power(APP_PWR_ST_LOW);
                        voice_post_file(NO23);
                        break;
                    case PWR_EVT_BATTERY_CRITICAL:
                        ESP_LOGI(TAG, "State: battery critical -> phat NO30");
                        app_state_set_power(APP_PWR_ST_LOW);
                        voice_post_file(NO30);
                        break;
                    case PWR_EVT_BATTERY_LOW_POWER_OFF:
                        ESP_LOGI(TAG, "State: battery low -> power off");
                        if (!power_off_request()) {
                            break;
                        }
                        /* Mirror nut nguon giu ~3s (xem POWER long-press o duoi):
                         * cat moi tieng dang cho, phat "Dang tat thiet bi, hen gap
                         * lai" DONG BO ngay truoc khi cat nguon that su. */
                        voice_abort_all(AUDIO_PREEMPT_NOW);
                        // Audio_PlayMP3File("off.mp3");
                        if(exitflag_set(true)){
                            ESP_LOGI(TAG, "Power OFF: battery critically low, cutting power");
                            poweroff();
                        }
                        break;
                    case PWR_EVT_BATTERY_FULL:
                        ESP_LOGI(TAG, "State: battery full");
                        app_state_set_power(APP_PWR_ST_FULL);
                        if (update_in_progress()) {
                            ESP_LOGI(TAG, "State: dang cap nhat -> bo qua tieng NO25");
                            break;
                        }
                        voice_post_file(NO25); // Pin da duoc sac day, vui long rut day sac
                        break;
                    case PWR_EVT_BATTERY_PERCENT_CHANGED:
                        ESP_LOGI(TAG, "State: battery percent changed -> notify agent");
                        Agent_NotifyBatteryChanged(m.u.power.value);
                        break;
                    default:
                        ESP_LOGI(TAG, "State: unknown power event=%d", m.u.power.evt);
                        break;
                }
            }
            else if (m.src == MSG_SRC_WIFI) {
                
                ESP_LOGI(TAG, "Wi-Fi event: %s", wifi_evt_to_str(m.u.wifi.evt));
                switch (m.u.wifi.evt) {
                    case WIFI_EVT_DISCONNECT_TIMEOUT:
                        // Mat Wi-Fi qua 180s -> LED do, nut nguon bao NO19 "khong
                        // co tin hieu mang" (theo s_net_led_ok), NO6 chi mot lan.
                        // Vong retry Wi-Fi van chay, van tu vao lai duoc.
                        ESP_LOGW(TAG, "State: mat Wi-Fi qua 180s -> bao NO6 mot lan");
                        led_task_post(LED_EVT_NET_DOWN);
                        s_net_led_ok = false;
                        s_wifi_down_announced = true;
                        voice_post_file(NO6);
                        break;
                    case WIFI_EVT_CONNECTFAIL_TIMEOUT:
                        ESP_LOGI(TAG, "State: Wi-Fi connect-fail timeout");
                        led_task_post(LED_EVT_NET_DOWN);
                        s_net_led_ok = false;
                        // WiFi tu no da that bai (duong NO6 rieng da lo) - khong
                        // can cho them den 180s de bao NO8 chong len.
                        pairing_link_timer_stop();
                        // Danh dau nhu the NO6 "mat mang" da duoc bao roi cho dot
                        // nay: neu khong, wifi_service se am tham retry STA nen
                        // sau khi give-up, sinh WIFI_EVT_DISCONNECTED, arm lai
                        // wifi_down_timer va bao NO6 lan 2 sau 180s nua cho cung
                        // mot lan fail nay. Se duoc mo lai (reset) khi nguoi dung
                        // vao lai pairing lan sau (pairing_link_timer_start()).
                        if (s_wifi_down_timer && esp_timer_is_active(s_wifi_down_timer)) {
                            esp_timer_stop(s_wifi_down_timer);
                        }
                        s_wifi_down_announced = true;
                        break;
                    case WIFI_EVT_DISCONNECT_POWERDOWN:
                        ESP_LOGI(TAG, "State: Wi-Fi disconnected for powerdown timer");
                        if (wifi_tcp_is_connected()) {
                            ESP_LOGI(TAG, "WiFi timeout ignored; connection restored");
                            break;
                        }
                        if (PoweroffwaitFlag() || softoffflag) {
                            ESP_LOGI(TAG, "WiFi timeout while powering off; skipping shutdown");
                            break;
                        }
                        ESP_LOGW(TAG, "WiFi disconnected for 5 minutes, initiating shutdown");
                        if (exitflag_set(true)) {
                        }
                        break;
                    case WIFI_EVT_CONNECTED: {
                        // Da tung mat wifi that su (khong phai lan connect dau
                        // tien luc boot) -> day la mot lan phuc hoi thuc su
                        bool was_disconnected = (s_app_state.wifi == APP_WIFI_ST_DISCONNECTED);
                        ESP_LOGI(TAG, "State: Wi-Fi connected");
                        led_task_post(LED_EVT_NET_UP);
                        s_net_led_ok = true;
                        wifi_down_timer_stop();   // mo lai quyen bao NO6 cho lan mat mang sau
                        app_state_set_wifi(APP_WIFI_ST_CONNECTED);

                        if (OTA_Https_IsRunning() || Agent_BankConfigInProgress()) {
                            break;
                        }
                        // Phien pair da ket thuc that bai -> khong tu start lai MQTT,
                        // cho nguoi dung bam giu (+) vao lai mode pair
                        if (s_pairing_link_failed) {
                            ESP_LOGI(TAG, "State: phien pair da that bai -> khong tu start MQTT");
                            break;
                        }
                        // Wi-Fi da co mang -> chuan bi start MQTT (xem mqtt_bootstrap_task)
                        if (s_app_state.mqtt == APP_MQTT_ST_STOPPED) {
                            wifi_tcp_stop_provisioning();         // dung AP Web truoc khi start MQTT
                            mqtt_ctrl_schedule_delayed_start();   // timer 3s -> WIFI_EVT_DELAYED_START_MQTT
                            if (!s_net_voice_pending) {
                                ESP_LOGI(TAG, "State: silent reconnect (outage < 45s, or NO5/NO29 already announced) -> no voice");
                            }
                            else {
                                s_net_voice_pending = false;
                                if (was_disconnected) {
                                    // Chi bao "ket noi mang thanh cong" khi day la
                                    // mot lan phuc hoi tu mat mang thuc su
                                    if (g_data_login.resetFactory == 1) {
                                        ESP_LOGI(TAG, "State: second time connect");
                                        voice_post_file2(NO5, NO29);
                                        pairing_link_timer_start_boot();
                                    } else {
                                        ESP_LOGI(TAG, "State: first time connect not play voice NO29 !!!!!");
                                        voice_post_file(NO5);
                                    }
                                }
                                else if (g_data_login.resetFactory == 1) {
                                    ESP_LOGI(TAG, "State: second time connect");
                                    voice_post_file2(NO5, NO29);
                                    pairing_link_timer_start_boot();
                                }
                                else {
                                    ESP_LOGI(TAG, "State: first time connect still play voice NO5 !!!!!");
                                    voice_post_file(NO5);
                                }
                            }
                            app_state_set_mqtt(APP_MQTT_ST_WAIT_START);
                        }
                        break;
                    }
                    case WIFI_EVT_DISCONNECTED:
                        ESP_LOGI(TAG, "State: Wi-Fi disconnected");
                        app_state_set_wifi(APP_WIFI_ST_DISCONNECTED);
                        wifi_down_timer_start();
                        offline_timer_start(0);
                        // Huy start MQTT dang cho + danh dau client chua start
                        mqtt_ctrl_cancel_delayed_start();
                        app_state_set_mqtt(APP_MQTT_ST_STOPPED);
                        break;
                    case WIFI_EVT_DELAYED_START_MQTT:
                        ESP_LOGI(TAG, "State: delayed MQTT start");
                        if (s_app_state.wifi == APP_WIFI_ST_CONNECTED && wifi_tcp_is_connected()) {
                            xTaskCreate(mqtt_bootstrap_task, "mqtt_bootstrap", 10240, NULL, 5, NULL);
                        }
                        break;
                    case WIFI_EVT_MQTT_BOOTSTRAP_OK:
                        ESP_LOGI(TAG, "State: MQTT bootstrap ok, client starting");
                        app_state_set_mqtt(APP_MQTT_ST_RUNNING);
                        break;
                    case WIFI_EVT_MQTT_BOOTSTRAP_FAILED:
                        app_state_set_mqtt(APP_MQTT_ST_STOPPED);
                        // Da het 180s va phat NO8 roi -> dung tu dong retry, cho
                        // nguoi dung chu dong vao lai mode pair (pairing_link_timer_start()
                        // se dat lai co nay).
                        if (s_pairing_link_failed) {
                            ESP_LOGW(TAG, "State: MQTT bootstrap failed, pairing already "
                                          "declared failed - not auto-retrying");
                        } else {
                            ESP_LOGW(TAG, "State: MQTT bootstrap failed, retry in 3s");
                            mqtt_ctrl_schedule_delayed_start();
                        }
                        break;
                    case WIFI_EVT_OFFLINE_TIMEOUT:
                        if (s_app_state.mqtt != APP_MQTT_ST_CONNECTED &&
                            !wifi_tcp_is_provisioning() &&
                            !softoffflag && !PoweroffwaitFlag() &&
                            !OTA_Https_IsRunning() && !Agent_BankConfigInProgress()) {
                            ESP_LOGW(TAG, "State: offline > 45s -> announce NO31");
                            led_task_post(s_app_state.wifi == APP_WIFI_ST_DISCONNECTED
                                          ? LED_EVT_NET_DOWN : LED_EVT_APP_DISCONNECTED);
                            s_offline_announced = true;
                            s_net_led_ok = false;
                            s_announce_reconnect = true;
                            s_net_voice_pending = true;
                            voice_post_file(NO31);
                        }
                        break;
                    case WIFI_EVT_PAIRING_LINK_TIMEOUT:
                        if (!s_pairing_link_active) {
                            ESP_LOGI(TAG, "State: pairing-link timeout event stale, ignored");
                            break;
                        }
                        pairing_session_fail("qua 180s chua lien ket duoc (SRS buoc 11-12)");
                        break;
                    case WIFI_EVT_AGENT_REG_TICK:
                        if (Agent_IotRegistrationDone()) {
                            agent_reg_timer_stop();
                        } else if (s_app_state.mqtt == APP_MQTT_ST_CONNECTED) {
                            Agent_IotRegistrationTick();
                        }
                        break;
                    default:
                        break;
                }
            }
            else if (m.src == MSG_SRC_REGION_TIMEOUT) {
                if (s_region_select_mode) {
                    region_select_exit_timeout();
                }
            }
            else if (m.src == MSG_SRC_HISTORY_TIMEOUT) {
                history_exit("timeout");
            }
            else if (m.src == MSG_SRC_HISTORY_BURST) {
                if (s_history_mode) {
                    uint32_t hist_busy = s_hist_busy_ms;
                    if (hist_busy != 0 &&
                        (uint32_t)(voice_now_ms() - hist_busy) < HISTORY_GUARD_MAX_MS) {
                        history_burst_arm_ms(HISTORY_BURST_RETRY_MS);
                    } else {
                        history_post(VOICE_CMD_HIST_ANNOUNCE);
                    }
                }
            }
            else if (m.src == MSG_SRC_HISTORY_REARM) {
                // voice_task da doc xong 1 giao dich -> bat dau dem 10s cho
                // thao tac tiep theo (cua so 10s tinh tu luc doc xong)
                if (s_history_mode) {
                    history_timer_arm();
                }
            }
            else if (m.src == MSG_SRC_FACTORY_COMBO_HOLD) {
                // SRS FW08: het ~3s giu ca (+) va FUNC -> vao ARMED (phat NO13)
                factory_reset_enter_armed();
            }
            else if (m.src == MSG_SRC_FACTORY_CONFIRM_TIMEOUT) {
                factory_reset_cancel_timeout();
            }
            ESP_LOGI(TAG, "process_task");
        }
    }
}

// ===== Forwarders into the unified queue =====
static void btn_to_process_forwarder(void *arg)
{
    QueueHandle_t q = (QueueHandle_t)arg;
    sb_btn_msg_t in;
    while (1) {
        if (xQueueReceive(q, &in, portMAX_DELAY) == pdTRUE) {
            ESP_LOGI(TAG, "Forward button event: id=%d type=%s gpio=%d", in.id, btn_evt_type_to_str(in.type), in.gpio);
            app_msg_t out = { .src = MSG_SRC_BTN };
            out.u.btn = in;
            out.u.btn.gpio = in.gpio;
            if (!process_q_send_normal(&out, pdMS_TO_TICKS(50))) {
                ESP_LOGE(TAG, "s_process_q full, LOST button event id=%d type=%s",
                         in.id, btn_evt_type_to_str(in.type));
                ap_log_heap("btn_drop");
            }
        }
    }
}

// Battery 事件回调 -> 转发到主队列
void battery_event_forward_cb(pwr_evt_t evt, int value, void *ctx)
{
    (void)ctx;
    ESP_LOGI(TAG, "Forward battery event: %s value=%d", pwr_evt_to_str(evt), value);
    app_msg_t m = { .src = MSG_SRC_POWER };
    m.u.power.evt = (pwr_evt_t)evt;
    m.u.power.value = value;
    process_q_send_normal(&m, 0);
}

void mqtt_to_queue_raw(const char *topic, int topic_len, const char *payload, int len)
{
    if (!s_process_mqtt_q) return;
    app_mqtt_msg_t m = {0};
    // duplicate topic
    m.topic = (char *)malloc(topic_len + 1);
    if (!m.topic) return;
    memcpy(m.topic, topic, topic_len);
    m.topic[topic_len] = '\0';
    // duplicate payload
    m.payload = (char *)malloc(len + 1);
    if (!m.payload) {
        free(m.topic);
        return;
    }
    memcpy(m.payload, payload, len);
    m.payload[len] = '\0';
    m.payload_len = len;
    app_msg_t out = { .src = MSG_SRC_MQTT };
    out.u.mqtt = m;
    // KHONG xQueueReset khi day: reset vut ca su kien nut nguon dang cho lan cac
    // ban tin MQTT khac, va leak topic/payload da malloc cua chung. Chi bo dung
    // ban tin nay va giai phong no.
    if (!process_q_send_mqtt(&out, pdMS_TO_TICKS(50))) {
        ESP_LOGE(TAG, "Notify queue full, dropping message");
        ap_log_heap("mqtt_raw_drop");
        free(m.topic);
        free(m.payload);
    }
}

// void mqtt_to_queue_raw_menoy(const char *topic, int topic_len, const char *payload, int len, int id, uint64_t money)
void mqtt_to_queue_raw_menoy(int id, uint64_t money, int len, const char *payload,
                             const char *bank_bin, const char *prefix_sound)
{
    if (!s_process_mqtt_q) return;
    app_mqtt_msg_t m = {0};
    // duplicate topic
    m.topic = (char *)malloc(5 + 1);
    if (!m.topic) return;
    memcpy(m.topic, "menoy", 5);
    m.topic[5] = '\0';
    // duplicate payload
    m.payload = (char *)malloc(strlen(payload) + 1);
    if (!m.payload) {
        free(m.topic);
        return;
    }
    memcpy(m.payload, payload, strlen(payload));
    m.payload[strlen(payload)] = '\0';
    m.payload_len = len;
    m.id = id;
    m.money = money;
    if (bank_bin && bank_bin[0]) {
        size_t blen = strlen(bank_bin);
        m.bank_bin = (char *)malloc(blen + 1);
        if (m.bank_bin) strcpy(m.bank_bin, bank_bin);
    }
    if (prefix_sound && prefix_sound[0]) {
        size_t plen = strlen(prefix_sound);
        m.prefix_sound = (char *)malloc(plen + 1);
        if (m.prefix_sound) strcpy(m.prefix_sound, prefix_sound);
    }
    app_msg_t out = { .src = MSG_SRC_MQTT };
    out.u.mqtt = m;
    // Nhu mqtt_to_queue_raw(): khong duoc xQueueReset ca hang doi.
    if (!process_q_send_mqtt(&out, pdMS_TO_TICKS(50))) {
        ESP_LOGE(TAG, "Notify queue full, dropping message");
        ap_log_heap("mqtt_menoy_drop");
        free(m.topic);
        free(m.payload);
        if (m.bank_bin) free(m.bank_bin);
        if (m.prefix_sound) free(m.prefix_sound);
    }
}

void btn_powerkey_msg(int mode, BaseType_t from_isr)
{
    sb_btn_msg_t in;
    in.id = SB_BTN_POWER;
    in.type = mode; // SB_BTN_EVT_SINGLE or SB_BTN_EVT_LONG
    app_msg_t out = { .src = MSG_SRC_BTN };
    out.u.btn = in;
    if (from_isr == 0)
    {
        // KHONG xQueueReset o day: reset se xoa sach ca ban tin MQTT dang cho va
        // leak topic/payload da malloc cua chung. Tha bo dung su kien nay.
        if (!process_q_send_normal(&out, pdMS_TO_TICKS(50)))
        {
            ESP_LOGE(TAG, "s_process_q full, LOST power key event mode=%d", mode);
            ap_log_heap("powerkey_drop");
        }
    }else
    {
        process_q_send_normal_from_isr(&out);
    }
}

// ===== Init / start =====
#define PROCESS_Q_LEN      32
#define PROCESS_MQTT_Q_LEN 16

void app_process_init(void)
{
    if (!s_process_q) {
        s_process_q = xQueueCreate(PROCESS_Q_LEN, sizeof(app_msg_t));
    }
    if (!s_process_mqtt_q) {
        s_process_mqtt_q = xQueueCreate(PROCESS_MQTT_Q_LEN, sizeof(app_msg_t));
    }
    if (!s_process_work_sem) {
        s_process_work_sem = xSemaphoreCreateCounting(
            PROCESS_Q_LEN + PROCESS_MQTT_Q_LEN, 0);
    }
    if (!s_voice_q) {
        s_voice_q = xQueueCreate(VOICE_Q_LEN, sizeof(voice_msg_t));
    }
}

void app_process_start(QueueHandle_t btn_queue)
{
    xTaskCreate(btn_to_process_forwarder, "btn_fwd", 2048+512, btn_queue, 5, NULL);
    xTaskCreatePinnedToCore(process_task, "proc", 10240, NULL, 5, NULL, 1);
    xTaskCreatePinnedToCore(voice_task, "voice", 5120, NULL, 5, NULL, 1);
}
