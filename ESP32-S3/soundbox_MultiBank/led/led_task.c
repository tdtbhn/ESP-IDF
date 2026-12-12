#include "led_task.h"
#include "led.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"

static const char *TAG = "LED_TASK";

#define LED_BLINK_ON_MS   500
#define LED_BLINK_OFF_MS  500
#define LED_QUEUE_LEN     8

typedef enum {
    MODE_RUNNING = 0,
    MODE_SOFT_OFF,
    MODE_UPDATING,     // OTA or bank-config update in progress: blue blink
    MODE_FACTORY,
    MODE_POWEROFF_WAIT,
} led_mode_t;

typedef enum {
    CONN_NO_NET = 0,   // red blink
    CONN_NET_ONLY,     // green blink: network up, app not connected yet
    CONN_APP_OK,       // green solid
    CONN_APP_LOST,     // red blink: had app session, lost it (SRS: keepalive lost)
} led_conn_t;

typedef enum {
    CHG_NONE = 0,      // off
    CHG_CHARGING,      // red solid (SRS charging table)
    CHG_FULL,          // green solid
} led_charge_t;

typedef struct {
    led_mode_t   mode;
    led_conn_t   conn;
    led_charge_t charge;
} led_sm_t;

static QueueHandle_t s_led_q = NULL;

static const char *evt_name(led_event_t e)
{
    switch (e) {
    case LED_EVT_NET_UP:           return "NET_UP";
    case LED_EVT_NET_DOWN:         return "NET_DOWN";
    case LED_EVT_APP_CONNECTED:    return "APP_CONNECTED";
    case LED_EVT_APP_DISCONNECTED: return "APP_DISCONNECTED";
    case LED_EVT_OTA_BEGIN:        return "OTA_BEGIN";
    case LED_EVT_OTA_END:          return "OTA_END";
    case LED_EVT_BANK_CFG_BEGIN:   return "BANK_CFG_BEGIN";
    case LED_EVT_BANK_CFG_END:     return "BANK_CFG_END";
    case LED_EVT_SOFT_OFF_ENTER:   return "SOFT_OFF_ENTER";
    case LED_EVT_POWEROFF_WAIT:    return "POWEROFF_WAIT";
    case LED_EVT_FACTORY_ENTER:    return "FACTORY_ENTER";
    case LED_EVT_CHARGE_BEGIN:     return "CHARGE_BEGIN";
    case LED_EVT_CHARGE_STOP:      return "CHARGE_STOP";
    case LED_EVT_CHARGE_FULL:      return "CHARGE_FULL";
    }
    return "?";
}

// Event -> state transition. Pure function of (state, event).
static void led_sm_step(led_sm_t *sm, led_event_t e)
{
    switch (e) {
    case LED_EVT_NET_UP:
        if (sm->conn == CONN_NO_NET) sm->conn = CONN_NET_ONLY;
        break;
    case LED_EVT_NET_DOWN:
        sm->conn = CONN_NO_NET;
        break;
    case LED_EVT_APP_CONNECTED:
        sm->conn = CONN_APP_OK;
        break;
    case LED_EVT_APP_DISCONNECTED:
        if (sm->conn == CONN_APP_OK) sm->conn = CONN_APP_LOST;
        break;
    case LED_EVT_OTA_BEGIN:
    case LED_EVT_BANK_CFG_BEGIN:
        sm->mode = MODE_UPDATING;
        break;
    case LED_EVT_OTA_END:
    case LED_EVT_BANK_CFG_END:
        if (sm->mode == MODE_UPDATING) sm->mode = MODE_RUNNING;
        break;
    case LED_EVT_SOFT_OFF_ENTER:
        sm->mode = MODE_SOFT_OFF;
        sm->charge = CHG_NONE;
        break;
    case LED_EVT_POWEROFF_WAIT:
        sm->mode = MODE_POWEROFF_WAIT;
        break;
    case LED_EVT_FACTORY_ENTER:
        sm->mode = MODE_FACTORY;
        break;
    case LED_EVT_CHARGE_BEGIN:
        sm->charge = CHG_CHARGING;
        break;
    case LED_EVT_CHARGE_STOP:
        sm->charge = CHG_NONE;
        break;
    case LED_EVT_CHARGE_FULL:
        sm->charge = CHG_FULL;
        break;
    }
}

// State -> LED pattern. The only place in the app that drives the driver.
// Priority: FACTORY > POWEROFF_WAIT > OTA > SOFT_OFF(charge) > RUNNING(conn).
static void led_apply(const led_sm_t *sm)
{
    switch (sm->mode) {
    case MODE_FACTORY:
        // factory/AT test drives channels directly; hands off here
        return;
    case MODE_POWEROFF_WAIT:
        led_off_all();
        return;
    case MODE_UPDATING:
        led_blink_chan(LED_CH_B, LED_BLINK_ON_MS, LED_BLINK_OFF_MS);
        return;
    case MODE_SOFT_OFF:
        switch (sm->charge) {
        case CHG_CHARGING: led_on_chan(LED_CH_R); return;
        case CHG_FULL:     led_on_chan(LED_CH_G); return;
        default:           led_off_all();         return;
        }
    case MODE_RUNNING:
    default:
        switch (sm->conn) {
        case CONN_APP_OK:   led_on_chan(LED_CH_G); return;
        case CONN_NET_ONLY: led_blink_chan(LED_CH_G, LED_BLINK_ON_MS, LED_BLINK_OFF_MS); return;
        default:            led_blink_chan(LED_CH_R, LED_BLINK_ON_MS, LED_BLINK_OFF_MS); return;
        }
    }
}

static void led_task(void *arg)
{
    led_sm_t sm = { .mode = MODE_RUNNING, .conn = CONN_NO_NET, .charge = CHG_NONE };
    led_sm_t applied = sm;
    led_apply(&sm);   // boot: no network yet -> red blink

    led_event_t e;
    while (1) {
        if (xQueueReceive(s_led_q, &e, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        led_sm_step(&sm, e);
        ESP_LOGI(TAG, "evt=%s -> mode=%d conn=%d charge=%d",
                 evt_name(e), sm.mode, sm.conn, sm.charge);
        if (memcmp(&applied, &sm, sizeof(sm)) != 0) {
            led_apply(&sm);
            applied = sm;
        }
    }
}

void led_task_start(int gpio_r, int gpio_g, int gpio_b, bool active_high)
{
    if (s_led_q) {
        ESP_LOGW(TAG, "led task already started");
        return;
    }
    led_rgb_init(gpio_r, gpio_g, gpio_b, active_high);
    s_led_q = xQueueCreate(LED_QUEUE_LEN, sizeof(led_event_t));
    if (!s_led_q) {
        ESP_LOGE(TAG, "queue create failed");
        return;
    }
    xTaskCreate(led_task, "led_task", 2560, NULL, 4, NULL);
}

void led_task_post(led_event_t evt)
{
    if (!s_led_q) {
        return;
    }
    if (xQueueSend(s_led_q, &evt, 0) != pdTRUE) {
        ESP_LOGW(TAG, "queue full, dropped evt=%s", evt_name(evt));
    }
}
