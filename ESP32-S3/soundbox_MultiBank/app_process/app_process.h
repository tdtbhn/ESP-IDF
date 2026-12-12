#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "soundbox_buttons.h"
#include "battery_charger.h"

#ifdef __cplusplus
extern "C" {
#endif

// ===== Unified process queue message =====
typedef enum {
    MSG_SRC_BTN,
    MSG_SRC_MQTT,
    MSG_SRC_POWER,
    MSG_SRC_WIFI,
    MSG_SRC_REGION_TIMEOUT,  // tu dong thoat che do chon mien giong sau thoi gian cho
    MSG_SRC_HISTORY_TIMEOUT, // het 10s khong thao tac -> thoat che do nghe lai lich su giao dich
    MSG_SRC_HISTORY_REARM,   // history_task da phat xong 1 giao dich -> arm lai cua so 10s
    MSG_SRC_HISTORY_BURST,   // het cua so gom phim (+)/(-) -> doc giao dich dich
    MSG_SRC_FACTORY_COMBO_HOLD,      // SRS FW08: het ~3s giu ca 2 nut (+) va Func
    MSG_SRC_FACTORY_CONFIRM_TIMEOUT, // SRS FW08: het 10s cho FUNC xac nhan reset factory
} msg_src_t;

typedef enum {
    WIFI_EVT_DISCONNECT_TIMEOUT,
    WIFI_EVT_CONNECTFAIL_TIMEOUT,
    WIFI_EVT_DISCONNECT_POWERDOWN,
    WIFI_EVT_DELAYED_START_MQTT,
    WIFI_EVT_CONNECTED,      // wifi_ctrl: da co IP
    WIFI_EVT_DISCONNECTED,   // wifi_ctrl: mat ket noi
    WIFI_EVT_MQTT_BOOTSTRAP_OK,     // mqtt_bootstrap_task: da xin dinh danh (hoac dung ban luu) + start MQTT thanh cong
    WIFI_EVT_MQTT_BOOTSTRAP_FAILED, // mqtt_bootstrap_task: khong lay duoc dinh danh hoac start MQTT that bai
    WIFI_EVT_OFFLINE_TIMEOUT,       // SRS FW12: mat ket noi qua 45s (1.5 chu ky keepalive 30s) -> phat NO31
    WIFI_EVT_PAIRING_LINK_TIMEOUT,  // SRS buoc 11-12: qua 180s tinh tu luc vao mode pair ma
                                     // chua "lien ket voi he thong" xong -> phat NO8, dung auto-retry
    WIFI_EVT_AGENT_REG_TICK,        // nhip kiem tra buoc dang ky oneM2M co bi treo khong
} app_wifi_evt_t;

// ===== App-level state machine (app_process la trung tam dieu phoi) =====
// Cac module (wifi_ctrl, mqtt_ctrl, battery...) KHONG goi lan nhau;
// chung chi post event vao queue, app_process cap nhat state va ra lenh.
typedef enum {
    APP_WIFI_ST_IDLE = 0,       // chua start wifi service
    APP_WIFI_ST_CONNECTED,      // da co IP
    APP_WIFI_ST_DISCONNECTED,   // mat ket noi / chua ket noi duoc
} app_wifi_state_t;

typedef enum {
    APP_MQTT_ST_STOPPED = 0,    // chua start client
    APP_MQTT_ST_WAIT_START,     // dang cho timer 3s de start
    APP_MQTT_ST_RUNNING,        // client da start, chua ket noi broker
    APP_MQTT_ST_CONNECTED,      // da ket noi broker
} app_mqtt_state_t;

typedef enum {
    APP_PWR_ST_DISCHARGE = 0,   // dung pin
    APP_PWR_ST_CHARGING,        // dang sac
    APP_PWR_ST_FULL,            // sac day
    APP_PWR_ST_LOW,             // pin yeu
} app_power_state_t;

typedef struct {
    app_wifi_state_t  wifi;
    app_mqtt_state_t  mqtt;
    app_power_state_t power;
} app_state_t;

// Doc trang thai hien tai (chi app_process duoc ghi)
const app_state_t *app_state_get(void);

// Message MQTT trong queue (thay the sb_mqtt_msg_t cua soundbox_mqtt cu)
typedef struct {
    char *topic;     // malloc'd, process_task se free
    char *payload;   // malloc'd, process_task se free
    int payload_len; // do dai payload
    int id;          // MSG_AUDIO_* (soundbox_function.h)
    uint64_t money;
    char *bank_bin;       // malloc'd, co the NULL
    char *prefix_sound;   // malloc'd, co the NULL
} app_mqtt_msg_t;

typedef struct {
    msg_src_t src;
    union {
        sb_btn_msg_t btn;
        app_mqtt_msg_t mqtt;
        struct { pwr_evt_t evt; int value; } power; // value: optional (e.g., mv)
        struct { app_wifi_evt_t evt; } wifi;
    } u;
} app_msg_t;

extern uint8_t voice_general_have_set;


extern uint8_t state_off ;

// Create the unified process queue (call before battery/buttons init)
void app_process_init(void);

// Spawn the button forwarder + process task (btn_queue: queue filled by soundbox_buttons)
void app_process_start(QueueHandle_t btn_queue);

// Unified queue handle (NULL before app_process_init)
QueueHandle_t app_process_queue(void);

// Post a message (returns false when queue is full or not created)
bool app_process_send(const app_msg_t *m);

// Soft-off (charging-only) state, set once at boot from the power-off flag
void app_process_set_softoff(bool en);
bool app_process_softoff(void);

// Battery event callback to pass to battery_init()
void battery_event_forward_cb(pwr_evt_t evt, int value, void *ctx);

// ===== Entry points called from other modules =====
// (mqtt_ctrl / soundbox_function)
void mqtt_to_queue_raw(const char *topic, int topic_len, const char *payload, int len);
void mqtt_to_queue_raw_menoy(int id, uint64_t money, int len, const char *payload,
                             const char *bank_bin, const char *prefix_sound);
// (power_ctrl)
void btn_powerkey_msg(int mode, BaseType_t from_isr);
int exitflag_set(bool mode);

void app_process_history_abort(void);

bool app_process_take_reconnect_announce(void);

void app_process_pairing_link_succeeded(void);

void app_process_post_voice_file(const char *file);

#ifdef __cplusplus
}
#endif
