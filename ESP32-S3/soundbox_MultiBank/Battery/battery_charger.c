#include "battery_charger.h"
#include "battery.h"

/* audio_player / wifi_tcp chi ton tai trong firmware day du (soundbox_MultiBank).
 * Project ban do pin rieng (soundbox_baterry) khong co hai module nay — va cung
 * khong can, vi o do khong co loa phat lan che do provisioning de gay sut ap.
 *
 * Dung __has_include thay vi #ifdef mot macro tu dat, de FILE NAY GIU NGUYEN
 * BYTE-IDENTICAL giua hai project: copy qua lai huong nao cung chay, khong phai
 * sua tay lan nao. GCC cua ESP-IDF ho tro __has_include trong C. */
#if defined(__has_include)
#  if __has_include("audio_player.h")
#    include "audio_player.h"
#    define BATT_HAS_AUDIO_PLAYER 1
#  endif
#  if __has_include("wifi_tcp.h")
#    include "wifi_tcp.h"
#    define BATT_HAS_WIFI_TCP 1
#  endif
#endif

#ifndef BATT_HAS_AUDIO_PLAYER
static inline bool audio_player_is_amp_on(void) { return false; }
#endif
#ifndef BATT_HAS_WIFI_TCP
static inline bool wifi_tcp_is_provisioning(void) { return false; }
#endif

#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

static const char *TAG = "BATT_CHG";

/* ---------------- Charger GPIOs (soundbox_v1_0) ---------------- */
#define CHARGER_CTRL_GPIO    GPIO_NUM_3    /* out, active low: enable charging */
#define CHARGER_DET_GPIO     GPIO_NUM_13   /* in, low = charging */
#define CHARGER_STDBY_GPIO   GPIO_NUM_14   /* in, low = charging */
#define CHARGER_VBUS_GPIO    GPIO_NUM_18   /* in, high = VBUS present */

/* ---------------- NTC (GPIO2 / ADC1_CH1) ---------------- */
#define NTC_ADC_CHANNEL       ADC_CHANNEL_1
#define NTC_ADC_ATTEN         ADC_ATTEN_DB_2_5
#define NTC_ADC_MAX_MV        1250
#define NTC_ADC_MAX_COUNT     4095
#define NTC_SAMPLES           8

/* Temperature hysteresis for blocking/resuming charge. */
#define T_LOW_OFF      (-10)
#define T_HIGH_OFF     (60)
#define T_LOW_RESUME   (-5)
#define T_HIGH_RESUME  (55)

/* ---------------- Battery poll cadence ----------------
 *
 * Nhip vong lap task nen. NTC phai duoc doc deu dan o nhip nay vi day la chan
 * an toan nhiet do - khong lien quan gi den viec bao % pin.
 */
#define BATT_POLL_PERIOD_MS   10000

/* Nhip task nen doc ADC PIN. Cham hon han nhip vong lap: so % bao ra ngoai gio
 * do battery_refresh_now() (bam nut) quyet dinh, task nen doc chi con lam MOT
 * viec la luoi an toan - phat hien pin tut ve nguong LOW/CRITICAL de con canh
 * bao va tu tat may ngay ca khi nguoi dung khong bam nut lan nao. 60s la du day
 * cho viec do, trong khi giam 6 lan so lan dung vao ADC. */
#define BATT_BG_READ_PERIOD_MS 60000

/* Dang sac thi task nen co duoc phep cap nhat so % bao ra ngoai khong?
 *   0 = khong: % chi doi khi bam nut, ke ca luc dang sac (mac dinh hien tai).
 *   1 = co:   % tu bo len trong luc sac, khong can bam nut.
 * De o 0 theo yeu cau "chi cap nhat khi bam nut". Doi thanh 1 neu muon nguoi
 * dung thay % tu tang trong luc cam sac ma khong phai dong vao may. */
#define BATT_BG_UPDATE_REPORTED_WHILE_CHARGING  0

#define BATT_POLL_TASK_STACK  4096
#define BATT_POLL_TASK_PRIO   3
/* BATTERY_LOW_PCT / BATTERY_CRITICAL_PCT: dinh nghia trong battery_charger.h,
 * dung chung voi app_process.c. */

#define CHARGER_TASK_STACK    4096
#define CHARGER_TASK_PRIO     4

static battery_event_cb_t s_evt_cb = NULL;
static void *s_evt_ctx = NULL;
static pwr_evt_t s_last_evt = PWR_EVT_CHARGING_STOP;

static bool s_charging = false;
static bool s_block = false;       /* temp block (NTC qua nong/lanh) */
static int s_session_offset_mv = 0;   /* I*R do duoc 1 lan dau phien sac, ap dung cho ca phien */

static int s_batt_mv = -1;
static int s_batt_percent = -1;
static int s_reported_mv = -1;
static int s_reported_pct = -1;

/* Xep hang cho battery_refresh_now() - xem giai thich trong ham do. */
static SemaphoreHandle_t s_refresh_lock = NULL;

static bool s_ocv_pause = false;

static void charger_apply_ctrl(void)
{
    gpio_set_level(CHARGER_CTRL_GPIO, (s_block || s_ocv_pause) ? 1 : 0);
}

static int s_ntc_last_temp_c = 25;
static int s_ntc_last_mv = -1;
static bool s_ntc_ready = false;
static adc_cali_handle_t s_ntc_cali_handle = NULL;

static TaskHandle_t s_charger_task_handle = NULL;

/* NTC temp(C) -> mV table (2.5dB atten, 12-bit), voltage decreasing with temp. */
typedef struct { int temp_c; float mv; } ntc_point_t;
static const ntc_point_t s_ntc_table[] = {
    { -10, 984.3113f }, { -9, 952.9111f }, { -8, 922.3156f }, { -7, 892.5219f }, { -6, 863.5273f },
    { -5, 835.3307f }, { -4, 807.9237f }, { -3, 781.3006f }, { -2, 755.4511f }, { -1, 730.3688f },
    {  0, 706.0397f }, {  1, 682.5312f }, {  2, 659.7402f }, {  3, 637.6555f }, {  4, 616.2637f },
    {  5, 595.5497f }, {  6, 575.4968f }, {  7, 556.0960f }, {  8, 537.3262f }, {  9, 519.1745f },
    { 10, 501.6231f }, { 11, 484.6342f }, { 12, 468.2181f }, { 13, 452.3641f }, { 14, 437.0519f },
    { 15, 422.2645f }, { 16, 407.9903f }, { 17, 394.2110f }, { 18, 380.9092f }, { 19, 368.0740f },
    { 20, 355.6877f }, { 21, 343.7551f }, { 22, 332.2327f }, { 23, 321.1095f }, { 24, 310.3686f },
    { 25, 300.0000f }, { 26, 289.9903f }, { 27, 280.3310f }, { 28, 271.0043f }, { 29, 262.0029f },
    { 30, 253.3165f }, { 31, 244.9564f }, { 32, 236.8916f }, { 33, 229.1156f }, { 34, 221.6159f },
    { 35, 214.3854f }, { 36, 207.4107f }, { 37, 200.6838f }, { 38, 194.1936f }, { 39, 187.9375f },
    { 40, 181.8976f }, { 41, 176.0561f }, { 42, 170.4182f }, { 43, 164.9744f }, { 44, 159.7239f },
    { 45, 154.6535f }, { 46, 149.7593f }, { 47, 145.0368f }, { 48, 140.4756f }, { 49, 136.0741f },
    { 50, 131.8246f }, { 51, 127.7222f }, { 52, 123.7591f }, { 53, 119.9330f }, { 54, 116.2391f },
    { 55, 112.6720f }, { 56, 109.2235f }, { 57, 105.8911f }, { 58, 102.6757f }, { 59, 99.5655f },
    { 60, 96.5613f }, { 61, 93.7009f }, { 62, 90.9353f }, { 63, 88.2649f }, { 64, 85.6840f },
    { 65, 83.1899f }, { 66, 80.7799f }, { 67, 78.4480f }, { 68, 76.1946f }, { 69, 74.0138f },
    { 70, 71.9058f },
};

static int ntc_interp_temp_from_mv(int mv)
{
    const size_t n = sizeof(s_ntc_table) / sizeof(s_ntc_table[0]);
    float fmv = (float)mv;
    if (fmv >= s_ntc_table[0].mv) return s_ntc_table[0].temp_c;
    if (fmv <= s_ntc_table[n - 1].mv) return s_ntc_table[n - 1].temp_c;
    for (size_t i = 0; i < n - 1; ++i) {
        float v_hi = s_ntc_table[i].mv;
        float v_lo = s_ntc_table[i + 1].mv;
        if (fmv <= v_hi && fmv >= v_lo) {
            int t_hi = s_ntc_table[i].temp_c;
            int t_lo = s_ntc_table[i + 1].temp_c;
            float ratio = (v_hi - fmv) / (v_hi - v_lo);
            return (int)(t_hi + (t_lo - t_hi) * ratio + 0.5f);
        }
    }
    return s_ntc_table[n - 1].temp_c;
}

static void ntc_channel_init(void)
{
    adc_oneshot_unit_handle_t handle = battery_adc_get_unit_handle();
    if (!handle) {
        ESP_LOGW(TAG, "NTC: battery ADC unit not ready, temp block disabled");
        return;
    }
    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = NTC_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_12,
    };
    if (adc_oneshot_config_channel(handle, NTC_ADC_CHANNEL, &chan_cfg) != ESP_OK) {
        ESP_LOGW(TAG, "NTC channel config failed, temp block disabled");
        return;
    }

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t cfg = {
        .unit_id  = ADC_UNIT_1,
        .chan     = NTC_ADC_CHANNEL,
        .atten    = NTC_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_12,
    };
    adc_cali_create_scheme_curve_fitting(&cfg, &s_ntc_cali_handle);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    adc_cali_line_fitting_config_t lcfg = {
        .unit_id  = ADC_UNIT_1,
        .atten    = NTC_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_12,
    };
    adc_cali_create_scheme_line_fitting(&lcfg, &s_ntc_cali_handle);
#endif

    s_ntc_ready = true;
}

static int ntc_read_mv(void)
{
    adc_oneshot_unit_handle_t handle = battery_adc_get_unit_handle();
    if (!s_ntc_ready || !handle) {
        return -1;
    }
    int64_t sum = 0;
    int got = 0;
    for (int i = 0; i < NTC_SAMPLES; ++i) {
        int raw = 0;
        if (adc_oneshot_read(handle, NTC_ADC_CHANNEL, &raw) == ESP_OK) {
            sum += raw;
            ++got;
        }
    }
    if (got == 0) {
        return -1;
    }
    int raw_avg = (int)(sum / got);
    int mv = 0;
    if (s_ntc_cali_handle && adc_cali_raw_to_voltage(s_ntc_cali_handle, raw_avg, &mv) == ESP_OK) {
        return mv;
    }
    return (int)((int64_t)raw_avg * NTC_ADC_MAX_MV / NTC_ADC_MAX_COUNT);
}

static void ntc_read_update(void)
{
    int mv = ntc_read_mv();
    if (mv < 0) {
        return;
    }
    s_ntc_last_mv = mv;
    s_ntc_last_temp_c = ntc_interp_temp_from_mv(mv);

    if ((s_ntc_last_temp_c < T_LOW_OFF || s_ntc_last_temp_c > T_HIGH_OFF) && !s_block) {
        ESP_LOGW(TAG, "Temp %dC out of range, block charging", s_ntc_last_temp_c);
        s_block = true;
        charger_apply_ctrl();
    } else if (s_block && s_ntc_last_temp_c >= T_LOW_RESUME && s_ntc_last_temp_c <= T_HIGH_RESUME) {
        ESP_LOGI(TAG, "Temp %dC back to safe range, unblock", s_ntc_last_temp_c);
        s_block = false;
        charger_apply_ctrl();
    }
}

#define BATTERY_CRITICAL_SHUTDOWN_GRACE_MS  30000

static esp_timer_handle_t s_critical_shutdown_timer = NULL;

static void battery_event_process(pwr_evt_t evt, int data, void *ctx);

static void critical_shutdown_timer_cb(void *arg)
{
    (void)arg;
    if (s_batt_percent >= 0 && s_batt_percent <= BATTERY_CRITICAL_PCT && !s_charging) {
        ESP_LOGW(TAG, "Critical battery %d%% (%dmV) unresolved after %ds, auto shutdown to protect device",
                 s_batt_percent, s_batt_mv, BATTERY_CRITICAL_SHUTDOWN_GRACE_MS / 1000);
        battery_event_process(PWR_EVT_BATTERY_LOW_POWER_OFF, s_batt_mv, s_evt_ctx);
    }

}

static void stop_critical_shutdown_timer(void)
{
    if (s_critical_shutdown_timer && esp_timer_is_active(s_critical_shutdown_timer)) {
        esp_timer_stop(s_critical_shutdown_timer);
    }
}

static void start_critical_shutdown_timer(void)
{
    if (!s_critical_shutdown_timer) {
        const esp_timer_create_args_t cfg = {
            .callback = critical_shutdown_timer_cb,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "batt_crit_off",
            .skip_unhandled_events = true,
        };
        if (esp_timer_create(&cfg, &s_critical_shutdown_timer) != ESP_OK) {
            return;
        }
    }
    if (esp_timer_is_active(s_critical_shutdown_timer)) {
        return; // da dang dem, khong dat lai tu dau
    }
    esp_timer_start_once(s_critical_shutdown_timer,
                         (uint64_t)BATTERY_CRITICAL_SHUTDOWN_GRACE_MS * 1000ULL);
}

/* ---------------- Event dedup + forward ---------------- */
static void battery_event_process(pwr_evt_t evt, int data, void *ctx)
{
    (void)ctx;
    pwr_evt_t cur_evt = evt;

    if (s_last_evt == PWR_EVT_CHARGING_STOP && evt == PWR_EVT_BATTERY_FULL) {
        cur_evt = PWR_EVT_CHARGING_BEGIN;
    }
    if (s_last_evt == PWR_EVT_BATTERY_FULL && evt == PWR_EVT_CHARGING_BEGIN) {
        return;
    }

    if (s_last_evt != cur_evt && cur_evt != PWR_EVT_NONE) {
        s_last_evt = cur_evt;
        if (s_evt_cb) {
            s_evt_cb(s_last_evt, data, s_evt_ctx);
        }
    }


    if (evt == PWR_EVT_CHARGING_BEGIN || evt == PWR_EVT_BATTERY_FULL) {
        stop_critical_shutdown_timer(); // cam sac lai -> huy hen tu tat dang dem (neu co)
    }
}

/* ---------------- Charger GPIO state machine ---------------- */
static void IRAM_ATTR charger_gpio_isr_handler(void *arg)
{
    (void)arg;
    BaseType_t hp = pdFALSE;
    gpio_intr_disable(CHARGER_VBUS_GPIO);
    if (s_charger_task_handle) {
        vTaskNotifyGiveFromISR(s_charger_task_handle, &hp);
    }
    if (hp) portYIELD_FROM_ISR();
}

static pwr_evt_t charger_read_evt(void)
{
    int vbus = gpio_get_level(CHARGER_VBUS_GPIO);
    if (vbus == 0) {
        s_charging = false;
        return PWR_EVT_CHARGING_STOP;
    }
    int val_chg = gpio_get_level(CHARGER_DET_GPIO);
    int val_std = gpio_get_level(CHARGER_STDBY_GPIO);
    if (val_std == 1 && val_chg == 1) {
        s_charging = false;
        return PWR_EVT_CHARGING_STOP;
    } else if (val_std == 0 && val_chg == 1) {
        s_charging = true;
        return PWR_EVT_BATTERY_FULL;
    }
    s_charging = true;
    return PWR_EVT_CHARGING_BEGIN;
}

static void charger_monitor_task(void *arg)
{
    (void)arg;
    pwr_evt_t cur_evt = charger_read_evt();
    battery_event_process(cur_evt, 0, s_evt_ctx);
    pwr_evt_t prev_evt = cur_evt;

    while (1) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        vTaskDelay(pdMS_TO_TICKS(20)); /* debounce VBUS transient */
        cur_evt = charger_read_evt();
        if (cur_evt != prev_evt && cur_evt != PWR_EVT_NONE) {
            battery_event_process(cur_evt, 1, NULL);
            prev_evt = cur_evt;
        }
        gpio_intr_enable(CHARGER_VBUS_GPIO);
    }
}

static void charger_gpio_init(void)
{
    gpio_config_t io_ctrl = {
        .pin_bit_mask = 1ULL << CHARGER_CTRL_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_ctrl);
    gpio_set_level(CHARGER_CTRL_GPIO, 0);

    gpio_config_t io_det = {
        .pin_bit_mask = 1ULL << CHARGER_DET_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_det);
    io_det.pin_bit_mask = 1ULL << CHARGER_STDBY_GPIO;
    gpio_config(&io_det);

    gpio_config_t io_vbus = {
        .pin_bit_mask = 1ULL << CHARGER_VBUS_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    gpio_config(&io_vbus);

    gpio_install_isr_service(0);
    gpio_isr_handler_add(CHARGER_VBUS_GPIO, charger_gpio_isr_handler, (void *)CHARGER_VBUS_GPIO);

    xTaskCreate(charger_monitor_task, "charger_mon", CHARGER_TASK_STACK, NULL,
                CHARGER_TASK_PRIO, &s_charger_task_handle);
}

#define INIT_PAUSE_MS               10000
#define CHARGER_PAUSE_MS            5000

#define CALIBRATE_PERIOD_MS         900000

#define BATT_DISCHARGE_SETTLE_MS  60000

static int s_charge_floor_pct   = -1;   /* dang sac:     % khong duoc lui */
static int s_discharge_ceil_pct = -1;   /* khong sac:    % khong duoc tien */
static TickType_t s_discharge_start_tick = 0;

static int charge_ratchet_apply(int percent, bool charging, bool is_reference)
{
    if (!charging) {
        if (s_charge_floor_pct >= 0) {
            /* Vua chuyen sac -> xa (moc chot sac con gia tri). Mo cua so on
             * dinh ke tu day. */
            s_discharge_start_tick = xTaskGetTickCount();
        }
        s_charge_floor_pct = -1;    /* rut sac -> don dep cho phien sac sau */

        bool settling = (xTaskGetTickCount() - s_discharge_start_tick)
                        < pdMS_TO_TICKS(BATT_DISCHARGE_SETTLE_MS);

        /* Tran xa: chi duoc di xuong (tru trong cua so on dinh o tren). Khong
         * co cua thoat is_reference nhu ben sac - ben sac can cua do vi offset
         * I*R hoc duoc co the troi lam chot nham qua cao; ben xa khong co
         * offset nao ca (mv = raw), nen mot so doc cao hon tran chi co the la
         * sai so, khong phai hieu chinh. */
        if (s_discharge_ceil_pct >= 0 && percent > s_discharge_ceil_pct) {
            if (!settling) {
                ESP_LOGI(TAG, "giu %d%% (mau nay ra %d%%): khong sac, %% khong duoc tien",
                         s_discharge_ceil_pct, percent);
                return s_discharge_ceil_pct;
            }
            ESP_LOGI(TAG, "nang tran %d%% -> %d%%: con trong %ds on dinh dau phien xa",
                     s_discharge_ceil_pct, percent, BATT_DISCHARGE_SETTLE_MS / 1000);
        }

        s_discharge_ceil_pct = percent;
        return percent;
    }

    s_discharge_ceil_pct = -1;      /* cam sac -> don dep cho phien xa sau */

    if (is_reference) {
        if (s_charge_floor_pct >= 0 && percent < s_charge_floor_pct) {
            ESP_LOGI(TAG, "ha moc chot %d%% -> %d%% theo OCV tham chieu moi",
                     s_charge_floor_pct, percent);
        }
        s_charge_floor_pct = percent;
        return percent;
    }

    if (s_charge_floor_pct >= 0 && percent < s_charge_floor_pct) {
        ESP_LOGI(TAG, "giu %d%% (mau nay ra %d%%): dang sac, %% khong duoc lui",
                 s_charge_floor_pct, percent);
        return s_charge_floor_pct;
    }

    s_charge_floor_pct = percent;
    return percent;
}

static bool battery_calibrate_session(bool charging, uint32_t pause_ms, bool reset_hyst)
{
    int raw_before = charging ? battery_adc_read_mv() : -1;
    bool need_pause = charging && !s_block;

    if (need_pause) {
        ESP_LOGI(TAG, "tam ngat sac %ums de doc dien ap tham chieu", (unsigned)pause_ms);
        s_ocv_pause = true;
        charger_apply_ctrl();
        vTaskDelay(pdMS_TO_TICKS(pause_ms));
    }

    int mv = battery_adc_read_mv_burst();

    if (need_pause) {
        s_ocv_pause = false;
        charger_apply_ctrl();
    }

    if (mv < 0) {
        ESP_LOGW(TAG, "battery_calibrate_session: doc pin that bai");
        return false;
    }

    s_session_offset_mv = 0;
    if (charging && raw_before >= 0) {
        s_session_offset_mv = raw_before - mv;
        ESP_LOGI(TAG, "offset tham chieu cho phien sac nay: %dmV", s_session_offset_mv);
        if (s_session_offset_mv > 200) {
            ESP_LOGW(TAG, "offset %dmV qua lon so voi I*R thuc te (~vai chuc mV) - "
                          "kiem tra diem do ADC/day/giac pin", s_session_offset_mv);
        }
    }

    /* Chi pha the giu o lan hieu chinh dinh ky / luc boot - xem reset_hyst
     * trong phan mo ta ham. Duong bam nut KHONG duoc pha, neu khong hysteresis
     * se vo hieu hoan toan trong suot phien sac. */
    if (reset_hyst) {
        battery_percent_hyst_reset();
    }

    /* is_reference = true: day la OCV sach, duoc phep ha moc chot - xem
     * charge_ratchet_apply(). */
    int percent = charge_ratchet_apply(battery_percent_from_mv(mv), charging, true);
    s_batt_mv = mv;
    s_batt_percent = percent;
    battery_adc_filter_seed((charging && raw_before >= 0) ? raw_before : mv);

    ESP_LOGI(TAG, "%d%% mv=%d%s", percent, mv,
             charging ? " [OCV tham chieu, da tam ngat sac]" : "");
    return true;
}

static bool battery_normal_reading(bool charging)
{
    int raw = battery_adc_read_mv_filtered();
    if (raw < 0) {
        ESP_LOGW(TAG, "battery_normal_reading: doc pin that bai");
        return false;
    }

    int mv = raw - (charging ? s_session_offset_mv : 0);
    /* is_reference = false: mau doc dinh ky chi duoc day moc chot len. */
    int percent = charge_ratchet_apply(battery_percent_from_mv(mv), charging, false);
    s_batt_mv = mv;
    s_batt_percent = percent;

    ESP_LOGI(TAG, "%d%% mv=%d (raw=%d%s)", percent, mv, raw,
             charging ? ", da tru offset tham chieu" : "");
    return true;
}

#define BATTERY_REPORT_DELTA_PCT  5

static int s_last_reported_percent = -1;

/* Ban PWR_EVT_BATTERY_PERCENT_CHANGED khi so BAO RA NGOAI da roi khoi gia tri
 * bao lan truoc it nhat BATTERY_REPORT_DELTA_PCT diem (ca hai chieu).
 * Goi tu ca hai duong: battery_refresh_now() (bam nut - duong chinh) va vong
 * poll nen (chi doi khi BATT_BG_UPDATE_REPORTED_WHILE_CHARGING = 1). */
static void emit_percent_changed_if_needed(void)
{
    int reported = battery_get_percent_reported();
    if (reported < 0) {
        return;             /* chua co phep do nao */
    }

    if (s_last_reported_percent < 0) {
        /* Lan doc dau tien chi nap moc, khong ban: bootstrap telemetry luc
         * ket noi da mang % nay di roi, ban them o day se thanh gui trung. */
        s_last_reported_percent = reported;
        return;
    }

    int delta = reported - s_last_reported_percent;
    if (delta < 0) {
        delta = -delta;
    }
    if (delta < BATTERY_REPORT_DELTA_PCT) {
        return;
    }

    /* Moc moi la chinh gia tri vua ban, khong phai boi so cua 15: nhu vay moi
     * lan ban deu cach lan truoc dung >= 15 diem du pin di len hay di xuong. */
    s_last_reported_percent = reported;
    if (s_evt_cb) {
        s_evt_cb(PWR_EVT_BATTERY_PERCENT_CHANGED, reported, s_evt_ctx);
    }
}

/* Muc canh bao pin yeu da phat: 0 = chua, 15 hoac 10 = mot trong hai moc.
 * Can latch rieng vi dedup theo s_last_evt trong battery_event_process() chi
 * thay "cung la PWR_EVT_BATTERY_LOW" nen se nuot mat lan nhac o moc 10%. */
static int s_low_warn_level = 0;

static void battery_poll_evaluate(int percent, int mv)
{
    emit_percent_changed_if_needed();

    if (percent == 0 && !s_charging) {
        battery_event_process(PWR_EVT_BATTERY_LOW_POWER_OFF, mv, s_evt_ctx);
    } else if (percent <= BATTERY_CRITICAL_PCT && !s_charging) {
        /* Bao NO30 MOT LAN (dedup theo s_last_evt trong battery_event_process)
         * roi bat dem lui 30s tu tat nguon. Khong nhac lai dinh ky nua. */
        battery_event_process(PWR_EVT_BATTERY_CRITICAL, 1, NULL);
        start_critical_shutdown_timer();
    } else if (percent <= BATTERY_LOW_PCT && !battery_is_vbus_plugged()) {
        /* Chot theo VBUS chu khong phai s_charging: cam sac nhung DET/STDBY deu
         * =1 thi s_charging van false, dung s_charging se van keu NO23. */
        int level = (percent <= BATTERY_LOW2_PCT) ? BATTERY_LOW2_PCT : BATTERY_LOW_PCT;
        // Chi bao khi tut xuong moc THAP hon, tranh pin dao dong 10<->11% lam keu lai
        if (s_low_warn_level == 0 || level < s_low_warn_level) {
            ESP_LOGI(TAG, "canh bao pin yeu moc %d%% (percent=%d%%)", level, percent);
            s_low_warn_level = level;
            s_last_evt = PWR_EVT_NONE;   // cho phep NO23 keu lai o moc moi
            battery_event_process(PWR_EVT_BATTERY_LOW, 1, NULL);
        }
    } else if (percent == 100 && battery_is_vbus_plugged()) {
        int val_chg = gpio_get_level(CHARGER_DET_GPIO);
        int val_std = gpio_get_level(CHARGER_STDBY_GPIO);
        ESP_LOGI(TAG, "Battery full check: DET=%d STDBY=%d", val_chg, val_std);
        if (val_std == 0 && val_chg == 1) {
            battery_event_process(PWR_EVT_BATTERY_FULL, mv, s_evt_ctx);
            s_charging = true;
        }
    } else {
        stop_critical_shutdown_timer();
        s_low_warn_level = 0;   // len tren 15% hoac cam sac -> mo lai ca hai moc
        if (s_last_evt == PWR_EVT_BATTERY_LOW || s_last_evt == PWR_EVT_BATTERY_CRITICAL) {
            s_last_evt = PWR_EVT_NONE;
        }
    }
}

static bool s_have_calib = false;
static TickType_t s_last_calib_tick = 0;
static TickType_t s_last_bg_read_tick = 0;
static bool s_prev_charging_seen = false;

static bool battery_calibrate_session_locked(bool charging, uint32_t pause_ms,
                                             bool reset_hyst)
{
    if (!s_refresh_lock) {
        return battery_calibrate_session(charging, pause_ms, reset_hyst);
    }
    xSemaphoreTake(s_refresh_lock, portMAX_DELAY);
    bool ok = battery_calibrate_session(charging, pause_ms, reset_hyst);
    xSemaphoreGive(s_refresh_lock);
    return ok;
}

static void battery_poll_task(void *arg)
{
    (void)arg;
    TickType_t last_wake = xTaskGetTickCount();

    while (1) {
        /* NTC chay MOI vong: day la chan an toan nhiet do, khong duoc thua theo
         * nhip doc pin o duoi. */
        ntc_read_update();

        if (s_prev_charging_seen && !s_charging) {
            ESP_LOGI(TAG, "vua rut sac -> do lai so chot");
            battery_refresh_now();
        }
        s_prev_charging_seen = s_charging;

        /* Doc ADC pin thua hon han nhip vong lap - xem BATT_BG_READ_PERIOD_MS. */
        if ((xTaskGetTickCount() - s_last_bg_read_tick) < pdMS_TO_TICKS(BATT_BG_READ_PERIOD_MS)) {
            vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(BATT_POLL_PERIOD_MS));
            continue;
        }

        if (audio_player_is_amp_on()) {
            vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(BATT_POLL_PERIOD_MS));      
            continue;
        }
        if (wifi_tcp_is_provisioning()) {
            vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(BATT_POLL_PERIOD_MS));
            continue;
        }

        s_last_bg_read_tick = xTaskGetTickCount();

        bool charging = s_charging;
        bool ok;

        if (!charging) {
            /* Khong sac -> khong I*R, doc thang moi tick, khong can tam ngat.
             * Cung la luc "don don" cho phien sac tiep theo. */
            ok = battery_normal_reading(false);
            s_have_calib = false;
        } else if (s_last_evt == PWR_EVT_BATTERY_FULL) {
            s_batt_percent = 100;
            /* Day moc chot len theo, de neu co roi khoi nhanh nay thi mau doc
             * dinh ky khong keo % tut lai xuong duoi 100 khi van dang cam sac. */
            s_charge_floor_pct = 100;
            ok = true;
        } else {
            bool due = !s_have_calib ||
                       (xTaskGetTickCount() - s_last_calib_tick) >= pdMS_TO_TICKS(CALIBRATE_PERIOD_MS);
            if (due) {
                /* Dau phien sac (chua co offset) hoac da qua 20 phut ke tu lan
                 * hieu chinh gan nhat — lam moi lai offset. */
                /* Hieu chinh dinh ky: duoc pha the giu (20 phut/lan, moc tham
                 * chieu moi cho ca phien). */
                ok = battery_calibrate_session_locked(true, CHARGER_PAUSE_MS, true);
                s_last_calib_tick = xTaskGetTickCount();
                s_have_calib = true;
            } else {
                ok = battery_normal_reading(true);
            }
        }

        if (ok) {
            if (!charging && s_batt_percent >= 0 && s_batt_percent <= BATTERY_LOW_PCT) {
                int before = s_batt_percent;
                battery_refresh_now();
                if (s_batt_percent != before) {
                    ESP_LOGI(TAG, "xac nhan lai vung canh bao: %d%% -> %d%%",
                             before, s_batt_percent);
                }
            }

#if BATT_BG_UPDATE_REPORTED_WHILE_CHARGING
            /* Dang sac -> cho phep task nen day so bao ra ngoai len theo, de
             * nguoi dung thay % tang ma khong phai bam nut. Khong ap dung luc
             * xa: xa thi so chi doi khi bam nut. */
            if (charging) {
                s_reported_mv  = s_batt_mv;
                s_reported_pct = s_batt_percent;
            }
#endif
            battery_poll_evaluate(s_batt_percent, s_batt_mv);
        }

        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(BATT_POLL_PERIOD_MS));
    }
}

/* ---------------- Public API ---------------- */
void battery_init(battery_event_cb_t cb, void *ctx)
{
    s_evt_cb = cb;
    s_evt_ctx = ctx;

    /* Phai tao TRUOC battery_poll_task va truoc khi nguoi dung kip bam nut. */
    if (!s_refresh_lock) {
        s_refresh_lock = xSemaphoreCreateMutex();
        if (!s_refresh_lock) {
            ESP_LOGE(TAG, "khong tao duoc mutex do pin");
        }
    }

    charger_gpio_init();

    esp_err_t ret = battery_adc_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "battery_adc_init failed: %s", esp_err_to_name(ret));
    } else {
        ntc_channel_init();
    }

    /* Doc dau tien: neu boot len da cam san sac thi day chinh la lan hieu
     * chinh dau tien cua phien sac nay; danh dau + luu moc thoi gian de
     * battery_poll_task tinh dung 5 phut ke tiep. */
    battery_calibrate_session(s_charging, INIT_PAUSE_MS, true);
    s_have_calib = s_charging;
    s_last_calib_tick = xTaskGetTickCount();
    s_last_bg_read_tick = xTaskGetTickCount();
    s_reported_mv  = s_batt_mv;
    s_reported_pct = s_batt_percent;
    s_prev_charging_seen = s_charging;

    ntc_read_update();

    if (!s_charging && !battery_is_vbus_plugged()) {
        if (s_batt_percent == 0) {
            battery_event_process(PWR_EVT_BATTERY_LOW_POWER_OFF, s_batt_mv, s_evt_ctx);
        } else if (s_batt_percent >= 0 && s_batt_percent <= BATTERY_CRITICAL_PCT) {
            battery_event_process(PWR_EVT_BATTERY_CRITICAL, 0, NULL);
        } else if (s_batt_percent >= 0 && s_batt_percent <= BATTERY_LOW_PCT) {
            // Chot luon moc da bao de vong poll dau tien khong phat NO23 lan 2
            s_low_warn_level = (s_batt_percent <= BATTERY_LOW2_PCT)
                             ? BATTERY_LOW2_PCT : BATTERY_LOW_PCT;
            battery_event_process(PWR_EVT_BATTERY_LOW, 0, NULL);
        }
    }

    ESP_LOGI(TAG, "init done: mv=%d percent=%d%% charging=%d", s_batt_mv, s_batt_percent, s_charging);

    xTaskCreate(battery_poll_task, "batt_poll", BATT_POLL_TASK_STACK, NULL, BATT_POLL_TASK_PRIO, NULL);
}

int battery_refresh_now(void)
{
    if (!s_refresh_lock) {
        ESP_LOGW(TAG, "battery_refresh_now goi truoc battery_init");
        return s_reported_pct;
    }
    xSemaphoreTake(s_refresh_lock, portMAX_DELAY);

    bool charging = s_charging;

    int raw = battery_adc_read_mv_burst();
    if (raw < 0) {
        ESP_LOGW(TAG, "do theo yeu cau that bai, giu nguyen %d%%", s_reported_pct);
        xSemaphoreGive(s_refresh_lock);
        return s_reported_pct;
    }

    int mv  = raw - (charging ? s_session_offset_mv : 0);
    int pct = charge_ratchet_apply(battery_percent_from_mv(mv), charging, false);

    /* Day la phep do chac chan nhat co duoc, tin hon mau doc nen - cap nhat ca
     * gia tri noi bo (nguong an toan) lan so bao ra ngoai. */
    s_batt_mv      = mv;
    s_batt_percent = pct;
    s_reported_mv  = mv;
    s_reported_pct = pct;

    battery_adc_filter_seed(raw);

    ESP_LOGI(TAG, "do theo yeu cau: %d%% mv=%d (raw=%d%s)", pct, mv, raw,
             charging ? ", da tru offset tham chieu" : "");

    xSemaphoreGive(s_refresh_lock);

    /* Ban su kien SAU khi nha khoa: callback chay tren task nay va co the goi
     * nguoc lai cac ham cua module (main.c goi battery_get_percent()...). */
    emit_percent_changed_if_needed();
    return pct;
}

int battery_get_mv(void)
{
    return s_reported_mv;
}

int battery_get_percent(void)
{
    return s_reported_pct;
}

/* Bac % pin bao ra ngoai - xem mo ta day du trong battery_charger.h */
#define BATTERY_REPORT_STEP 5

int battery_get_percent_reported(void)
{
    int percent = s_batt_percent;

    if (percent < 0) {
        return -1;
    }
    if (percent >= 100) {
        return 100;
    }
    return (percent / BATTERY_REPORT_STEP) * BATTERY_REPORT_STEP;
}

bool battery_is_charging(void)
{
    return s_charging;
}

bool battery_is_temp_block(void)
{
    return s_block;
}

int battery_get_temperature_c(void)
{
    return s_ntc_last_temp_c;
}

int battery_get_ntc_mv(void)
{
    return s_ntc_last_mv;
}

bool battery_is_vbus_plugged(void)
{
    return gpio_get_level(CHARGER_VBUS_GPIO) == 1;
}
