
#ifndef __BATTERY_CHARGER_H__
#define __BATTERY_CHARGER_H__

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Nguong % pin dung chung cho canh bao pin yeu (SRS: 15%/10% -> "Pin yeu,
 * vui long cam sac", 5% -> "Thiet bi sap sap nguon..."). Dat o day de
 * app_process.c dung chung, khong hard-code lai 15/5 o noi khac. */
#define BATTERY_LOW_PCT       15
#define BATTERY_LOW2_PCT      10   /* nhac lai "Pin yeu" lan 2 */
#define BATTERY_CRITICAL_PCT  5

typedef enum {
    PWR_EVT_NONE = 0,
    PWR_EVT_CHARGING_BEGIN,
    PWR_EVT_CHARGING_STOP,
    PWR_EVT_BATTERY_LOW,           /* 15% va 10%, khong sac: "Pin yeu, vui long cam sac" */
    PWR_EVT_BATTERY_CRITICAL,      /* <=5%, khong sac: "Thiet bi sap sap nguon..." */
    PWR_EVT_BATTERY_LOW_POWER_OFF, /* ==0%, khong sac: chu dong tat nguon */
    PWR_EVT_BATTERY_FULL,
    PWR_EVT_BATTERY_PERCENT_CHANGED,
} pwr_evt_t;

typedef void (*battery_event_cb_t)(pwr_evt_t evt, int value, void *ctx);

/**
 * @brief Init charger GPIOs + NTC + the battery ADC (battery_adc_init()), then
 *        start the task that polls voltage/percent/temperature and forwards
 *        PWR_EVT_* to cb as charge/battery state changes.
 */
void battery_init(battery_event_cb_t cb, void *ctx);

int battery_refresh_now(void);

/**
 * @brief Dien ap pin cua lan do theo yeu cau gan nhat, mV. -1 truoc lan dau.
 *
 * DUNG YEN giua hai lan battery_refresh_now() - khong phai mau doc nen moi
 * nhat. Xem s_reported_mv trong battery_charger.c.
 */
int battery_get_mv(void);

/**
 * @brief % pin cua lan do theo yeu cau gan nhat, 0/5/.../100. -1 truoc lan dau.
 *
 * DUNG YEN giua hai lan battery_refresh_now(). Nguong canh bao pin yeu / tu
 * tat may KHONG chay tren gia tri nay ma tren gia tri noi bo do task nen cap
 * nhat, nen pin van duoc bao ve du nguoi dung khong bam nut lan nao.
 */
int battery_get_percent(void);

/**
 * @brief % pin SONG, lam tron xuong boi cua 5 - danh cho telemetry / giam sat.
 *
 * Khac battery_get_percent(): ham do tra ve so CHOT theo lan bam nut gan nhat
 * (thu nguoi dung nghe/nhin thay), con ham nay bam theo gia tri noi bo do task
 * nen cap nhat, nen no van chay du nguoi dung khong bam nut lan nao. Dung ham
 * nay cho moi thu gui ra ngoai thiet bi.
 */
int battery_get_percent_reported(void);

/** True while actively charging (VBUS in, not yet full, not temp-blocked). */
bool battery_is_charging(void);

/** True when the NTC has forced the charger off for being outside safe range. */
bool battery_is_temp_block(void);

/** Last NTC-derived temperature, degrees C. */
int battery_get_temperature_c(void);

/** Last NTC pin voltage, mV. */
int battery_get_ntc_mv(void);

/** True when VBUS is physically present, regardless of charge/full/block state. */
bool battery_is_vbus_plugged(void);

#ifdef __cplusplus
}
#endif

#endif /* __BATTERY_CHARGER_H__ */
