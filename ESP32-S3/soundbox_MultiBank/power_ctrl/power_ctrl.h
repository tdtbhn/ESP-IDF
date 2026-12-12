#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
// Requires GPIO ISR service installed by app (gpio_install_isr_service) before start_longpress_power_off
// Uses FreeRTOS timers internally


typedef enum {
    POWER_OFF_FLAG_UNKNOWN = 0,
    POWER_OFF_FLAG_POWER_KEY = 1,
    POWER_OFF_FLAG_CHARGE = 2,
    POWER_OFF_FLAG_RESTART = 3,
} power_off_flag_t;

// Configure power key and hold pins
void power_ctrl_init(int gpio_key, bool key_active_low, int gpio_hold);
// Blocking wait: long-press power key for N milliseconds to turn on; returns true if powered on
bool power_wait_longpress_power_on(int long_ms);
// Set PWR_HOLD high/low
void power_hold_set(bool on);
void power_hold_off(void);
// Monitor long-press to power off (set hold low) when pressed for N milliseconds
void power_start_longpress_power_off_task(int long_ms);

void poweroff(void);
void poweroff_fac(void);
// true neu day la yeu cau tat nguon dau tien; false neu dang tat roi
bool power_off_request(void);
bool PoweroffwaitFlag(void);
bool get_power_status(void);
power_off_flag_t appGetPoweroffFlag(void);
bool appSetPoweroffFlag(power_off_flag_t flag);
#ifdef __cplusplus
}
#endif
