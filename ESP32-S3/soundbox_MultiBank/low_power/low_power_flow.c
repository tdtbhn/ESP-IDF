#include "low_power_flow.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_pm.h"
#include "esp_sleep.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "board.h"
#include "board_def.h"
#include "led.h"

static const char *TAG = "LP_FLOW";
#if CONFIG_PM_ENABLE
static esp_pm_lock_handle_t s_lock_no_ls = NULL;
#endif

static void config_button_wakeup(void)
{
    // 启用GPIO唤醒，但延迟到sleep前启用中断以避免运行时ISR触发
    // esp_sleep_enable_gpio_wakeup();
    // gpio_wakeup_enable calls removed to prevent ISR timeout during runtime
}

static void config_out_hold(void)
{
    gpio_hold_en(GPIO_POWER_HOLD);
    gpio_deep_sleep_hold_en();
}

esp_err_t lp_flow_init(bool light_sleep)
{
    config_button_wakeup();

    config_out_hold();

    // Wi‑Fi 省电（Modem Sleep）
    ESP_LOGI(TAG, "Enable WiFi Modem PS");
    esp_err_t err = esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    if (err != ESP_OK) ESP_LOGW(TAG, "wifi_set_ps: %s", esp_err_to_name(err));

    // 允许 Wi‑Fi 唤醒 Light Sleep
    esp_sleep_enable_wifi_wakeup();

#if CONFIG_PM_ENABLE
    // 允许自动 Light Sleep
    esp_pm_config_t pm = {
        .max_freq_mhz = 80,
        .min_freq_mhz = 40,
        .light_sleep_enable = light_sleep,
    };
    err = esp_pm_configure(&pm);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_pm_configure not supported: %s", esp_err_to_name(err));
    } else {
        ESP_ERROR_CHECK(esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "busy", &s_lock_no_ls));
    }
#endif

    if(light_sleep){
        lp_flow_enable_wakeup();
    }

    return ESP_OK;
}

esp_err_t lp_flow_enter_online_low_power(void)
{
    wifi_config_t cfg;
    if (esp_wifi_get_config(WIFI_IF_STA, &cfg) == ESP_OK) {
        if (cfg.sta.listen_interval == 0) {
            cfg.sta.listen_interval = 10;  // 增加listen_interval以节省功耗
            esp_wifi_set_config(WIFI_IF_STA, &cfg);
        }
    }
    return ESP_OK;
}

void lp_flow_lock_busy(void)
{
#if CONFIG_PM_ENABLE
    if (s_lock_no_ls) esp_pm_lock_acquire(s_lock_no_ls);
#endif
}

void lp_flow_unlock_busy(void)
{
#if CONFIG_PM_ENABLE
    if (s_lock_no_ls) esp_pm_lock_release(s_lock_no_ls);
#endif
}

void lp_flow_deinit(void)
{

}

void lp_flow_enable_wakeup(void)
{
    // 在进入Light Sleep前调用，启用GPIO唤醒中断
    // gpio_wakeup_enable(BUTTON_POWER_ID, GPIO_INTR_LOW_LEVEL);
    // gpio_wakeup_enable(BUTTON_VOLDOWN_ID, GPIO_INTR_LOW_LEVEL);
    // gpio_wakeup_enable(BUTTON_VOLUP_ID, GPIO_INTR_LOW_LEVEL);
    // gpio_wakeup_enable(BUTTON_FUNC_ID, GPIO_INTR_LOW_LEVEL);
    // esp_sleep_enable_gpio_wakeup();
}
