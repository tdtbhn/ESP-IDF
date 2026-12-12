
#include "battery.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "kalman_filter.h"

static const char *TAG = "BATT_ADC";

/* ---------------- Hardware configuration ---------------- */
#define BATT_ADC_UNIT        ADC_UNIT_1
#define BATT_ADC_CHANNEL     ADC_CHANNEL_0    /* GPIO1 on ESP32-S3 */
#define BATT_ADC_ATTEN       ADC_ATTEN_DB_2_5 /* ~0..1250 mV at the pin */
#define BATT_ADC_BITWIDTH    ADC_BITWIDTH_12  /* the ESP32-S3 SAR is 12 bit */
#define BATT_DIVIDER_RATIO    3.84f
#define BATT_ADC_SAMPLES     64
#define BATT_ADC_TRIM        8
#define BATT_ADC_SAMPLE_GAP_US   200

/* Fallback full-scale at the pin when no eFuse calibration is available
 * (ESP32-S3 datasheet, 2.5 dB attenuation). */
#define BATT_ADC_VMAX_MV     1250
#define BATT_ADC_MAX_COUNT   4095             /* 2^12 - 1 */

#define BATT_MON_TASK_STACK  4096
#define BATT_MON_TASK_PRIO   3

static adc_oneshot_unit_handle_t s_adc_handle = NULL;
static adc_cali_handle_t s_cali_handle = NULL;
static SemaphoreHandle_t s_lock = NULL;
static bool s_inited = false;
static float s_ratio = BATT_DIVIDER_RATIO;

/* Shared between reads, guarded by s_lock — kept static to keep 256 B off the
 * stack of every caller. */
static int s_samples[BATT_ADC_SAMPLES];

static bool battery_adc_cali_init(void)
{
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id  = BATT_ADC_UNIT,
        .chan     = BATT_ADC_CHANNEL,
        .atten    = BATT_ADC_ATTEN,
        .bitwidth = BATT_ADC_BITWIDTH,
    };
    if (adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_cali_handle) == ESP_OK) {
        ESP_LOGI(TAG, "calibration scheme: curve fitting");
        return true;
    }
#endif
#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    adc_cali_line_fitting_config_t line_cfg = {
        .unit_id  = BATT_ADC_UNIT,
        .atten    = BATT_ADC_ATTEN,
        .bitwidth = BATT_ADC_BITWIDTH,
    };
    if (adc_cali_create_scheme_line_fitting(&line_cfg, &s_cali_handle) == ESP_OK) {
        ESP_LOGI(TAG, "calibration scheme: line fitting");
        return true;
    }
#endif
    ESP_LOGW(TAG, "no eFuse calibration, falling back to %d mV full scale", BATT_ADC_VMAX_MV);
    return false;
}

esp_err_t battery_adc_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }

    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }

    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id  = BATT_ADC_UNIT,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    esp_err_t ret = adc_oneshot_new_unit(&unit_cfg, &s_adc_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "adc_oneshot_new_unit failed: %s", esp_err_to_name(ret));
        goto fail;
    }

    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten    = BATT_ADC_ATTEN,
        .bitwidth = BATT_ADC_BITWIDTH,
    };
    ret = adc_oneshot_config_channel(s_adc_handle, BATT_ADC_CHANNEL, &chan_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "adc_oneshot_config_channel failed: %s", esp_err_to_name(ret));
        goto fail;
    }

    battery_adc_cali_init();

    s_inited = true;
    ESP_LOGI(TAG, "init done: oneshot mode, unit=%d chan=%d %d samples ratio=%.2f",
             BATT_ADC_UNIT + 1, BATT_ADC_CHANNEL, BATT_ADC_SAMPLES, BATT_DIVIDER_RATIO);
    return ESP_OK;

fail:
    if (s_adc_handle) {
        adc_oneshot_del_unit(s_adc_handle);
        s_adc_handle = NULL;
    }
    vSemaphoreDelete(s_lock);
    s_lock = NULL;
    return ret;
}

void battery_adc_deinit(void)
{
    if (s_adc_handle) {
        adc_oneshot_del_unit(s_adc_handle);
        s_adc_handle = NULL;
    }
    if (s_cali_handle) {
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
        adc_cali_delete_scheme_curve_fitting(s_cali_handle);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
        adc_cali_delete_scheme_line_fitting(s_cali_handle);
#endif
        s_cali_handle = NULL;
    }
    if (s_lock) {
        vSemaphoreDelete(s_lock);
        s_lock = NULL;
    }
    s_inited = false;
}

static int raw_to_pin_mv(int raw)
{
    int mv = 0;
    if (s_cali_handle && adc_cali_raw_to_voltage(s_cali_handle, raw, &mv) == ESP_OK) {
        return mv;
    }
    /* Uncalibrated approximation */
    return (int)((int64_t)raw * BATT_ADC_VMAX_MV / BATT_ADC_MAX_COUNT);
}

/* Fire a burst of conversions into s_samples.
 * Returns the number of samples actually stored. */
static int battery_adc_collect(void)
{
    int n = 0;
    for (int i = 0; i < BATT_ADC_SAMPLES; ++i) {
        int raw = 0;
        esp_err_t ret = adc_oneshot_read(s_adc_handle, BATT_ADC_CHANNEL, &raw);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "adc_oneshot_read: %s", esp_err_to_name(ret));
            continue;
        }
        s_samples[n++] = raw;
#if BATT_ADC_SAMPLE_GAP_US > 0
        esp_rom_delay_us(BATT_ADC_SAMPLE_GAP_US);
#endif
    }
    return n;
}

esp_err_t battery_adc_read(int *batt_mv, int *pin_mv, int *raw_out)
{
    if (!s_inited) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);

    int n = battery_adc_collect();
    if (n < (2 * BATT_ADC_TRIM + 1)) {
        ESP_LOGE(TAG, "not enough samples: %d", n);
        xSemaphoreGive(s_lock);
        return ESP_FAIL;
    }

    /* Insertion sort, then drop the extremes to reject ripple spikes. */
    for (int i = 1; i < n; ++i) {
        int key = s_samples[i];
        int j = i - 1;
        while (j >= 0 && s_samples[j] > key) {
            s_samples[j + 1] = s_samples[j];
            --j;
        }
        s_samples[j + 1] = key;
    }
    int sum = 0;
    int used = n - 2 * BATT_ADC_TRIM;
    for (int i = BATT_ADC_TRIM; i < n - BATT_ADC_TRIM; ++i) {
        sum += s_samples[i];
    }
    int raw_avg = sum / used;

    xSemaphoreGive(s_lock);

    int mv_pin = raw_to_pin_mv(raw_avg);
    int mv_batt = (int)(mv_pin * s_ratio);

    if (raw_out) {
        *raw_out = raw_avg;
    }
    if (pin_mv) {
        *pin_mv = mv_pin;
    }
    if (batt_mv) {
        *batt_mv = mv_batt;
    }
    return ESP_OK;
}

int battery_adc_read_mv(void)
{
    int mv = 0;
    return battery_adc_read(&mv, NULL, NULL) == ESP_OK ? mv : -1;
}
#define BATT_BURST_SAMPLES   16
#define BATT_BURST_TRIM       4   /* bo 4 thap nhat + 4 cao nhat, con 8 de tinh */
#define BATT_BURST_GAP_MS    20   /* 2 tick o CONFIG_FREERTOS_HZ=100 */

int battery_adc_read_mv_burst(void)
{
    int mv[BATT_BURST_SAMPLES];
    int n = 0;
    int64_t t0 = esp_timer_get_time();

    for (int i = 0; i < BATT_BURST_SAMPLES; ++i) {
        int v = battery_adc_read_mv();
        if (v > 0) {
            mv[n++] = v;
        }
        if (i + 1 < BATT_BURST_SAMPLES) {
            vTaskDelay(pdMS_TO_TICKS(BATT_BURST_GAP_MS));
        }
    }

    if (n < (2 * BATT_BURST_TRIM + 1)) {
        ESP_LOGW(TAG, "doc gom: chi duoc %d/%d lan doc", n, BATT_BURST_SAMPLES);
        return n > 0 ? mv[n / 2] : -1;
    }

    for (int i = 1; i < n; ++i) {
        int key = mv[i];
        int j = i - 1;
        while (j >= 0 && mv[j] > key) {
            mv[j + 1] = mv[j];
            --j;
        }
        mv[j + 1] = key;
    }

    int sum = 0;
    int used = n - 2 * BATT_BURST_TRIM;
    for (int i = BATT_BURST_TRIM; i < n - BATT_BURST_TRIM; ++i) {
        sum += mv[i];
    }
    int avg = sum / used;

    /* Do thoi gian that: moi lan doc ton them ~13ms cho 64 nhip chuyen doi
     * ngoai BATT_BURST_GAP_MS, nen tong thuc te dai hon 20*30ms kha nhieu. */
    ESP_LOGI(TAG, "doc gom %d lan / %dms: %dmV (thap %d, cao %d, dung %d gia tri giua)",
             n, (int)((esp_timer_get_time() - t0) / 1000), avg, mv[0], mv[n - 1], used);
    return avg;
}

static _adc_kalman_filter_t_ s_batt_kf;

#define BATT_KF_MAX_STEP_MV   80

#define BATT_KF_STUCK_CONFIRM_N   3

static int s_batt_kf_reject_streak = 0;

int battery_adc_read_mv_filtered(void)
{
    int mv = battery_adc_read_mv();
    if (mv < 0) {
        return -1;
    }

    if (s_batt_kf.init_data != 0) {
        int diff = mv - (int)s_batt_kf.kalman_adc_old;
        if (diff > BATT_KF_MAX_STEP_MV || diff < -BATT_KF_MAX_STEP_MV) {
            if (++s_batt_kf_reject_streak < BATT_KF_STUCK_CONFIRM_N) {
                ESP_LOGW(TAG, "outlier tu choi (%d/%d): raw=%dmV uoc luong hien tai=%dmV (chenh %dmV > %dmV)",
                         s_batt_kf_reject_streak, BATT_KF_STUCK_CONFIRM_N,
                         mv, (int)s_batt_kf.kalman_adc_old, diff, BATT_KF_MAX_STEP_MV);
                return (int)s_batt_kf.kalman_adc_old;
            }
            /* Bi tu choi du BATT_KF_STUCK_CONFIRM_N lan lien tiep - chap nhan
             * day la gia tri that, seed lai bo loc tu dau thay vi tiep tuc
             * chan. */
            ESP_LOGW(TAG, "outlier lap lai %d lan lien tiep - coi la gia tri that (%dmV), seed lai bo loc",
                     s_batt_kf_reject_streak, mv);
            s_batt_kf.init_data = 0;
            s_batt_kf_reject_streak = 0;
        } else {
            s_batt_kf_reject_streak = 0;
        }
    }

    /* mv thuc te ~3000-4300, nam gon trong uint16_t (toi da 65535) - an toan
     * ep kieu truc tiep, khong can kep bien. */
    return (int)ADC_Kalman_Filter((uint16_t)mv, &s_batt_kf);
}

void battery_adc_filter_reset(void)
{
    s_batt_kf.init_data = 0;
    s_batt_kf_reject_streak = 0;
}

void battery_adc_filter_seed(int mv)
{
    s_batt_kf.init_data = 0;
    (void)ADC_Kalman_Filter((uint16_t)mv, &s_batt_kf);
    s_batt_kf_reject_streak = 0;
}

void battery_adc_set_ratio(float ratio)
{
    if (ratio > 0.0f) {
        s_ratio = ratio;
    }
}

float battery_adc_get_ratio(void)
{
    return s_ratio;
}

adc_oneshot_unit_handle_t battery_adc_get_unit_handle(void)
{
    return s_adc_handle;
}

esp_err_t battery_adc_calibrate_ratio(int actual_batt_mv, float *out_ratio)
{
    int pin_mv = 0;
    esp_err_t ret = battery_adc_read(NULL, &pin_mv, NULL);
    if (ret != ESP_OK) {
        return ret;
    }
    if (actual_batt_mv <= 0 || pin_mv <= 0) {
        return ESP_ERR_INVALID_ARG;
    }

    float ratio = (float)actual_batt_mv / (float)pin_mv;
    ESP_LOGI(TAG, "calibrate: pin=%dmV ref=%dmV -> ratio %.3f (was %.3f)",
             pin_mv, actual_batt_mv, ratio, s_ratio);
    s_ratio = ratio;
    if (out_ratio) {
        *out_ratio = ratio;
    }
    return ESP_OK;
}

#define BATT_PCT_STEPS  11

static const struct {
    int16_t mv;
    int8_t  pct;
} s_batt_curve[BATT_PCT_STEPS] = {
    {3500,   0}, {3570,  10}, {3626,  20}, {3674,  30},
    {3718,  40}, {3760,  50}, {3815,  60}, {3877,  70},
    {3945,  80}, {4017,  90}, {4100, 100},
};

#define BATT_PCT_HYST  5

static int s_pct_step_held = -1;

void battery_percent_hyst_reset(void)
{
    s_pct_step_held = -1;
}

int battery_percent_from_mv(int mv)
{
    int pct;

    if (mv <= s_batt_curve[0].mv) {
        pct = 0;
    } else if (mv >= s_batt_curve[BATT_PCT_STEPS - 1].mv) {
        pct = 100;
    } else {
        /* Noi suy tuyen tinh trong doan chua mv */
        pct = 0;
        for (int i = 0; i < BATT_PCT_STEPS - 1; ++i) {
            int v0 = s_batt_curve[i].mv;
            int v1 = s_batt_curve[i + 1].mv;
            if (mv < v1) {
                int p0 = s_batt_curve[i].pct;
                int p1 = s_batt_curve[i + 1].pct;
                pct = p0 + (mv - v0) * (p1 - p0) / (v1 - v0);
                break;
            }
        }
    }

    int step = ((pct + 2) / 5) * 5;
    if (step > 100) {
        step = 100;
    } else if (step < 5) {
        step = 5; // xem giai thich "khong bao gio tra ve 0%" o dau ham
    }

    /* Chua di du xa khoi bac dang giu -> giu nguyen bac cu. */
    if (s_pct_step_held >= 0 &&
        pct > s_pct_step_held - BATT_PCT_HYST &&
        pct < s_pct_step_held + BATT_PCT_HYST) {
        step = s_pct_step_held;
    }

    s_pct_step_held = step;
    return step;
}

esp_err_t battery_adc_read_percent(int *percent, int *batt_mv)
{
    int mv = 0;
    esp_err_t ret = battery_adc_read(&mv, NULL, NULL);
    if (ret != ESP_OK) {
        return ret;
    }
    if (batt_mv) {
        *batt_mv = mv;
    }
    if (percent) {
        *percent = battery_percent_from_mv(mv);
    }
    return ESP_OK;
}

static void battery_adc_monitor_task(void *arg)
{
    uint32_t period_ms = (uint32_t)(uintptr_t)arg;
    TickType_t last_wake = xTaskGetTickCount();

    while (1) {
        int raw = 0, pin_mv = 0, batt_mv = 0;
        if (battery_adc_read(&batt_mv, &pin_mv, &raw) == ESP_OK) {
            int pct = battery_percent_from_mv(batt_mv);
            ESP_LOGI(TAG, "raw=%d pin=%dmV batt=%dmV %d%%", raw, pin_mv, batt_mv, pct);
        } else {
            ESP_LOGW(TAG, "read failed");
        }
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(period_ms));
    }
}

esp_err_t battery_adc_start_monitor(uint32_t period_ms)
{
    esp_err_t ret = battery_adc_init();
    if (ret != ESP_OK) {
        return ret;
    }
    if (xTaskCreate(battery_adc_monitor_task, "batt_adc", BATT_MON_TASK_STACK,
                    (void *)(uintptr_t)period_ms, BATT_MON_TASK_PRIO, NULL) != pdPASS) {
        ESP_LOGE(TAG, "failed to create monitor task");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
