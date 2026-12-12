#include "power_ctrl.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/timers.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_system.h"
// For shutdown prompt playback
#include "audio_player.h"
#include "soundbox_audio_res.h"
#include <sys/stat.h>
#include "battery_charger.h"
#include "led_task.h"
#include "fs_guard.h"

static const char *TAG = "POWER";

#define CHARG_POWER_OFF_FLAG  "/spiffs/config/.POWEROFF"

static int s_key_gpio = -1;
static bool s_key_active_low = true;
static int s_hold_gpio = -1;
static TimerHandle_t s_off_timer = NULL;
static int s_off_long_ms = 0;
static TimerHandle_t s_on_timer = NULL;
static int s_on_long_ms = 0;
static SemaphoreHandle_t s_on_sem = NULL;

#ifndef portYIELD_FROM_ISR
// Fallback no-op if macro not visible to IntelliSense; RTOS port will handle scheduling anyway
#define portYIELD_FROM_ISR(x) do { (void)(x); } while(0)
#endif


static QueueHandle_t power_process_q = NULL;

static uint32_t current_tick = 0;
static bool long_flag = false;
static volatile bool poweroffwait = false;
static portMUX_TYPE s_off_mux = portMUX_INITIALIZER_UNLOCKED;

extern void btn_powerkey_msg(int mode, BaseType_t from_isr);
extern int exitflag_set(bool mode);

bool appSetPoweroffFlag(power_off_flag_t flag){
    fs_guard_take();
    FILE *f = fopen(CHARG_POWER_OFF_FLAG, "wb+");
    if (f) {
        fwrite(&flag, sizeof(flag), 1, f);
        fclose(f);
    } else {
        ESP_LOGE(TAG, "open %s failed", CHARG_POWER_OFF_FLAG);
    }
    fs_guard_give();
    return true;
}

void appClearPoweroffFlag(void){
    fs_guard_take();
    remove(CHARG_POWER_OFF_FLAG);
    fs_guard_give();
}

power_off_flag_t appGetPoweroffFlag(void){
     struct stat st;
    power_off_flag_t flag = POWER_OFF_FLAG_UNKNOWN;

    if (stat(CHARG_POWER_OFF_FLAG, &st) == -1) {
        ESP_LOGE(TAG, "File does not exist: %s", CHARG_POWER_OFF_FLAG);
        return flag;
    }

    fs_guard_take();
    FILE *f = fopen(CHARG_POWER_OFF_FLAG, "rb");
    if (f) {
        fread(&flag, sizeof(flag), 1, f);
        fclose(f);
    } else {
        ESP_LOGE(TAG, "open %s failed", CHARG_POWER_OFF_FLAG);
    }
    fs_guard_give();

    return flag;
}

static bool key_read_pressed(void)
{
    int level = gpio_get_level(s_key_gpio);
    return s_key_active_low ? (level == 0) : (level != 0);
}

bool PoweroffwaitFlag(void){

    return poweroffwait;
}

// Test-and-set: chi luong dau tien nhan true, cac yeu cau tat nguon sau bi chan.
// Goi TRUOC khi phat tieng tat may de khoa phim ngay trong luc dang phat.
bool power_off_request(void)
{
    bool first = false;
    portENTER_CRITICAL(&s_off_mux);
    if (!poweroffwait) {
        poweroffwait = true;
        first = true;
    }
    portEXIT_CRITICAL(&s_off_mux);
    if (!first) {
        ESP_LOGW(TAG, "Power OFF dang chay, bo qua yeu cau lap");
    }
    return first;
}

void poweroff(void)
{
    power_off_request();
    led_task_post(LED_EVT_POWEROFF_WAIT);
    if(battery_is_charging()){
        appSetPoweroffFlag(POWER_OFF_FLAG_CHARGE);
        while(key_read_pressed()){
            vTaskDelay(250 / portTICK_PERIOD_MS);
        }
        esp_restart();
    }else{
        appSetPoweroffFlag(POWER_OFF_FLAG_POWER_KEY);
        vTaskDelay(250 / portTICK_PERIOD_MS);
        power_hold_set(false);
    }
}

void poweroff_fac(void)
{
    if (!power_off_request()) {
        return;
    }
    led_task_post(LED_EVT_POWEROFF_WAIT);

    if (battery_is_charging()) {
        appSetPoweroffFlag(POWER_OFF_FLAG_CHARGE);
    } else {
        appSetPoweroffFlag(POWER_OFF_FLAG_POWER_KEY);
    }

    vTaskDelay(250 / portTICK_PERIOD_MS);

    power_hold_set(false);
}

// 播放关机提示音后断电的工作任务
static void power_off_worker(void *arg)
{
    int m = 0;
    int pwr_on = 0;

    while (1)
    {
        if (xQueueReceive(power_process_q, &m, portMAX_DELAY) == pdTRUE) {
            if(m == 1) {
                if(pwr_on) {
                    pwr_on = false;
                    continue;
                }
                btn_powerkey_msg(1, 0);
            } else if(m == 2) {
                if(exitflag_set(true)){
                    ESP_LOGI(TAG, "Power OFF: prompt done, cutting power");
                    // poweroff();
                    break;
                }else{
                    long_flag = false;
                    pwr_on = true;
                }
            }
        }
    }
    vTaskDelete(NULL);
}

bool get_power_status(void)
{
    bool power_status = key_read_pressed();
    return !power_status;
}

void power_ctrl_init(int gpio_key, bool key_active_low, int gpio_hold)
{
    s_key_gpio = gpio_key;
    s_key_active_low = key_active_low;
    s_hold_gpio = gpio_hold;

    if (s_key_gpio >= 0) {
        gpio_config_t k = {
            .pin_bit_mask = 1ULL << s_key_gpio,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = key_active_low ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
            .pull_down_en = key_active_low ? GPIO_PULLDOWN_DISABLE : GPIO_PULLDOWN_ENABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        gpio_config(&k);
    }
    if (s_hold_gpio >= 0) {
        gpio_config_t h = {
            .pin_bit_mask = 1ULL << s_hold_gpio,
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        gpio_config(&h);
        gpio_set_level(s_hold_gpio, 0);
    }
}

static void on_timer_cb(TimerHandle_t xTimer)
{
    // 计时到达：认为长按成立，拉高保持并通知主流程
    if (s_hold_gpio >= 0) gpio_set_level(s_hold_gpio, 1);
    if (s_on_sem) xSemaphoreGive(s_on_sem);
}

uint32_t IRAM_ATTR get_tick_ms_isr() {
    return xTaskGetTickCountFromISR() * portTICK_PERIOD_MS;
}

static void key_isr_on(void* arg)
{
    int level = gpio_get_level(s_key_gpio);
    bool pressed = s_key_active_low ? (level == 0) : (level != 0);
    BaseType_t hp = pdFALSE;
    if (pressed) {
        if (s_on_timer) xTimerChangePeriodFromISR(s_on_timer, pdMS_TO_TICKS(s_on_long_ms), &hp);
        if (s_on_timer) xTimerStartFromISR(s_on_timer, &hp);
    } else {
        if (s_on_timer) xTimerStopFromISR(s_on_timer, &hp);
    }
    portYIELD_FROM_ISR(hp);
}

bool power_wait_longpress_power_on(int long_ms)
{
    s_on_long_ms = long_ms;
    if (!s_on_timer) {
        s_on_timer = xTimerCreate("pwr_on", pdMS_TO_TICKS(long_ms), pdFALSE, NULL, on_timer_cb);
    }
    if (!s_on_sem) {
        s_on_sem = xSemaphoreCreateBinary();
    }
    // 安装临时 ISR 处理上电长按
    if (s_key_gpio >= 0) {
        gpio_set_intr_type(s_key_gpio, GPIO_INTR_ANYEDGE);
        gpio_isr_handler_add(s_key_gpio, key_isr_on, NULL);
        gpio_intr_enable(s_key_gpio);
    }
    // 等待长按到达
    xSemaphoreTake(s_on_sem, portMAX_DELAY);
    // 清理临时 ISR（关机长按会在后续函数重新注册另一个 ISR）
    if (s_key_gpio >= 0) {
        gpio_isr_handler_remove(s_key_gpio);
        gpio_intr_disable(s_key_gpio);
    }
    ESP_LOGI(TAG, "Power ON by long-press");
    return true;
}

void power_hold_set(bool on)
{
    if (s_hold_gpio >= 0){
        gpio_hold_dis(s_hold_gpio);  // 先禁用保持以允许电平改变
        gpio_set_level(s_hold_gpio, on ? 1 : 0);
        gpio_hold_en(s_hold_gpio);  // 再启用保持以保持电平
    } 
}

void power_hold_off(void)
{
    power_hold_set(false);
}


static void off_timer_cb(TimerHandle_t xTimer)
{
    // 定时器回调在 timer 任务上下文，避免阻塞：启动工作任务同步播放提示音后再关机
    (void)xTimer;
    // xTaskCreate(power_off_worker, "pwr_off_work", 4096, NULL, 5, NULL);
    long_flag = true;
    int out = 2;
    if (power_process_q) {
        if (xQueueSend(power_process_q, &out, 0) != pdTRUE) {
            ESP_LOGW(TAG, "power_process_q full in off_timer_cb");
        }
    }
}

static void key_isr(void* arg)
{
    // 边沿中断：根据电平判断按下/松开，按下时启动定时器，松开时取消
    int level = gpio_get_level(s_key_gpio);
    bool pressed = s_key_active_low ? (level == 0) : (level != 0);
    BaseType_t hp = pdFALSE;
    int out = 0;
    if (pressed) {
        if (s_off_timer) xTimerChangePeriodFromISR(s_off_timer, pdMS_TO_TICKS(s_off_long_ms), &hp);
        if (s_off_timer) xTimerStartFromISR(s_off_timer, &hp);

        current_tick = get_tick_ms_isr();
    } else {
        if (s_off_timer) xTimerStopFromISR(s_off_timer, &hp);

        if((get_tick_ms_isr() - current_tick > 100) && (current_tick != 0)) {
            if(!long_flag){
                out = 1; // 短按
                xQueueSendFromISR(power_process_q, &out, &hp);
            }
        }

    }
    portYIELD_FROM_ISR(hp);
}

void power_start_longpress_power_off_task(int long_ms)
{
    s_off_long_ms = long_ms;
    if (!s_off_timer) {
        s_off_timer = xTimerCreate("pwr_off", pdMS_TO_TICKS(long_ms), pdFALSE, NULL, off_timer_cb);
    }
    // 配置按键为双沿中断，使用 ISR + 软件定时器实现长按（节省任务栈）
    if (s_key_gpio >= 0) {
        gpio_set_intr_type(s_key_gpio, GPIO_INTR_ANYEDGE);
        gpio_isr_handler_add(s_key_gpio, key_isr, NULL);
        gpio_intr_enable(s_key_gpio);
    }

    power_process_q = xQueueCreate(3, sizeof(int));

    xTaskCreate(power_off_worker, "pwr_off_work", 4096, NULL, 5, NULL);
}
