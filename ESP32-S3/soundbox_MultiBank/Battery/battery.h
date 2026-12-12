#ifndef __BATTERY_H__
#define __BATTERY_H__

#include "esp_err.h"
#include "esp_adc/adc_oneshot.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Configure ADC1 one-shot mode for battery sensing (GPIO1, 2.5dB,
 *        12-bit) and set up calibration. Must be called once before any read.
 */
esp_err_t battery_adc_init(void);

/**
 * @brief Release the ADC unit and calibration handles.
 */
void battery_adc_deinit(void);

/**
 * @brief Read the battery voltage.
 *
 * Fires a burst of BATT_ADC_SAMPLES conversions, drops the extremes, averages
 * the rest and multiplies by the resistor divider ratio. Blocks for the
 * duration of the burst (~13 ms at the default sample gap).
 *
 * @param[out] batt_mv  Battery voltage in mV (after divider). May be NULL.
 * @param[out] pin_mv   Voltage at the ADC pin in mV (before divider). May be NULL.
 * @param[out] raw      Averaged raw ADC code. May be NULL.
 *
 * @return ESP_OK on success, ESP_ERR_INVALID_STATE if not initialized.
 */
esp_err_t battery_adc_read(int *batt_mv, int *pin_mv, int *raw);

/**
 * @brief Convenience wrapper: battery voltage in mV, or -1 on error.
 */
int battery_adc_read_mv(void);

/**
 * @brief Doc gom nhieu lan, TRAI THEO THOI GIAN, roi lay trung binh da cat hai
 *        dau - phep do chac chan nhat module nay cung cap.
 *
 * Khac biet so voi battery_adc_read_mv(): ham kia ban 64 nhip chuyen doi trong
 * ~13ms, chi khu duoc nhieu ADC/ripple. Ham nay lay 20 lan doc cach nhau 30ms
 * (~0,9s), nen mot dot sut ap do TAI (loa danh, radio TX) chi dinh mot phan so
 * lan doc va bi buoc cat hai dau loai bo.
 *
 * CHAN ~0,9s. Danh cho phep do theo yeu cau (bam nut xem % pin) - dung goi
 * trong vong poll nen.
 *
 * @return Dien ap pin mV (CHUA tru offset I*R neu dang sac), hoac -1 neu loi.
 */
int battery_adc_read_mv_burst(void);

/**
 * @brief Battery voltage in mV, smoothed through a scalar Kalman filter
 *        (KalmanFilter/kalman_filter.c) to reject single-sample ADC/ripple
 *        noise. Use this instead of battery_adc_read_mv() for continuous
 *        polling (see battery_normal_reading() in battery_charger.c) — it is
 *        what stops a single noisy sample from flipping the reported percent
 *        across a 5% step boundary and back.
 *
 * Do NOT use this for the one-shot OCV calibration read
 * (battery_calibrate_session()): that read is deliberately a clean
 * instantaneous snapshot taken right after pausing the charger, and blending
 * it with filter history from before the pause would corrupt the reference.
 * Call battery_adc_filter_seed() with that raw reading so the filter re-seeds
 * from the fresh reference instead of drifting into it.
 *
 * @return Filtered battery voltage in mV, or -1 on read error.
 */
int battery_adc_read_mv_filtered(void);

/**
 * @brief Seed the Kalman filter directly with a known-good voltage (e.g. a
 *        fresh OCV calibration reading), so the very next call to
 *        battery_adc_read_mv_filtered() is gated against THIS trustworthy
 *        value instead of blending against old history.
 *
 * Prefer this over battery_adc_filter_reset(): a blind reset leaves the next
 * raw sample to seed itself with no outlier protection at all (the gate only
 * compares once a baseline exists) - a glitch landing on that unprotected
 * seed sample becomes the new "trusted" baseline. Seeding with a value you
 * already know is good closes that gap.
 *
 * @param[in] mv  Known-good battery voltage in mV to seed the filter with.
 */
void battery_adc_filter_seed(int mv);

/**
 * @brief Blindly clear the filter's history with no reference value to seed
 *        it from - the next raw sample becomes the new baseline UNPROTECTED
 *        by the outlier gate. Prefer battery_adc_filter_seed() whenever a
 *        trustworthy reference value is available (it always is in this
 *        codebase's current callers).
 */
void battery_adc_filter_reset(void);

/**
 * @brief Convert a battery voltage to a charge percentage.
 *
 * Maps 3500 mV to 0% and 4100 mV to 100% through the Li-ion discharge curve
 * (not a straight line — the curve is flat through the middle of the range),
 * then rounds to the nearest multiple of 5 (needed so the low-battery flow in
 * Battery/battery_charger.c can tell 15/10% apart from the critical 5% mark).
 *
 * Pass it a voltage taken while NOT charging, or a value already corrected for
 * the charger's I*R drop — see battery_calibrate_session() and
 * battery_normal_reading() in Battery/battery_charger.c. A raw reading taken
 * while actively charging and not yet corrected will overstate the charge.
 *
 * @param[in] mv  Battery voltage in mV.
 * @return 0, 5, 10, 15 ... 100.
 */
int battery_percent_from_mv(int mv);

/**
 * @brief Pha the giu cua tre (hysteresis) trong battery_percent_from_mv().
 *
 * battery_percent_from_mv() giu nguyen bac cu cho den khi gia tri noi suy di
 * du xa, de vai mV nhieu khong lat qua lat lai bac hien thi. Goi ham nay khi
 * vua co mot phep do dang tin hon han moi thu the giu do dua tren - cu the la
 * OCV that do duoc sau khi tam ngat IC sac (battery_calibrate_session()) - de
 * lan tinh ke tiep lay dung bac lam tron, khong bi keo ve bac cu.
 */
void battery_percent_hyst_reset(void);

/**
 * @brief Read the battery and return its charge percentage.
 *
 * A thin wrapper over battery_adc_read() + battery_percent_from_mv(). Same
 * caveat as battery_percent_from_mv(): call it while not charging, or expect
 * the result to run high while a charger is actively pushing current in.
 *
 * @param[out] percent  0, 5, 10, 15 ... 100. May be NULL.
 * @param[out] batt_mv  Voltage the percentage was derived from. May be NULL.
 */
esp_err_t battery_adc_read_percent(int *percent, int *batt_mv);

/**
 * @brief Start a task that reads and logs the battery voltage periodically.
 *
 * @param[in] period_ms  Sampling period, e.g. 10000 for every 10 s.
 */
esp_err_t battery_adc_start_monitor(uint32_t period_ms);

/**
 * @brief Override the resistor divider ratio used to turn the pin voltage into
 *        the battery voltage. Defaults to BATT_DIVIDER_RATIO.
 */
void battery_adc_set_ratio(float ratio);

/**
 * @brief Current divider ratio.
 */
float battery_adc_get_ratio(void);

/**
 * @brief Derive the divider ratio from a reference measurement.
 *
 * Measure the real battery voltage with a multimeter, pass it here, and the
 * ratio that makes battery_adc_read() agree with it is computed, applied and
 * logged. Hardcode the logged value into BATT_DIVIDER_RATIO afterwards — it is
 * not persisted across reboots.
 *
 * @param[in]  actual_batt_mv  Battery voltage measured externally, in mV.
 * @param[out] out_ratio       Computed ratio. May be NULL.
 */
esp_err_t battery_adc_calibrate_ratio(int actual_batt_mv, float *out_ratio);

/**
 * @brief Underlying ADC1 oneshot unit handle, for a sibling module that needs
 *        to configure another channel on the same physical unit (e.g. the
 *        charger's NTC channel) instead of claiming ADC_UNIT_1 a second time.
 *        NULL until battery_adc_init() succeeds.
 */
adc_oneshot_unit_handle_t battery_adc_get_unit_handle(void);

#ifdef __cplusplus
}
#endif

#endif /* __BATTERY_ADC_H__ */
