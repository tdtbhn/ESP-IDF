#include "led.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "low_power_flow.h"

static const char *TAG = "LED";

typedef struct {
    int gpio;
    uint32_t on_ms;
    uint32_t off_ms;
    bool blinking;
    bool state;
    esp_timer_handle_t timer;
} led_chan_t;

static led_chan_t s_ch[3] = {
    { .gpio = -1 }, { .gpio = -1 }, { .gpio = -1 }
};
static bool s_active_high = true;
static bool s_blink_active = false;  // Track if any channel is blinking for low-power lock

static void update_low_power_lock(void)
{
    bool any_blinking = false;
    for (int i = 0; i < 3; ++i) {
        if (s_ch[i].blinking) {
            any_blinking = true;
            break;
        }
    }
    if (any_blinking && !s_blink_active) {
        lp_flow_lock_busy();
        s_blink_active = true;
        ESP_LOGD(TAG, "Low power locked due to LED blinking");
    } else if (!any_blinking && s_blink_active) {
        lp_flow_unlock_busy();
        s_blink_active = false;
        ESP_LOGD(TAG, "Low power unlocked, no LED blinking");
    }
}

static inline void apply_level(int gpio, bool on)
{
    if (gpio < 0) return;
    int level = on ? 1 : 0;
    if (!s_active_high) level = !level;
    gpio_hold_dis(gpio);  // 先禁用hold以允许电平改变
    gpio_set_level(gpio, level);
    gpio_hold_en(gpio);  // 重新启用hold以保持状态
}

static void timer_cb(void *arg)
{
    led_chan_t *c = (led_chan_t *)arg;
    if (!c->blinking || c->on_ms == 0 || c->off_ms == 0) return;
    c->state = !c->state;
    apply_level(c->gpio, c->state);
    uint64_t next_us = (uint64_t)(c->state ? c->on_ms : c->off_ms) * 1000ULL;
    esp_timer_start_once(c->timer, next_us);
}

void led_rgb_init(int gpio_r, int gpio_g, int gpio_b, bool active_high)
{
    s_active_high = active_high;
    int gpios[3] = { gpio_r, gpio_g, gpio_b };
    for (int i = 0; i < 3; ++i) {
        s_ch[i].gpio = gpios[i];
        s_ch[i].on_ms = s_ch[i].off_ms = 0;
        s_ch[i].blinking = false;
        s_ch[i].state = false;
        if (s_ch[i].gpio >= 0) {
            gpio_config_t io = {
                .pin_bit_mask = 1ULL << s_ch[i].gpio,
                .mode = GPIO_MODE_OUTPUT,
                .pull_up_en = GPIO_PULLUP_DISABLE,
                .pull_down_en = GPIO_PULLDOWN_DISABLE,
                .intr_type = GPIO_INTR_DISABLE,
            };
            gpio_config(&io);
            apply_level(s_ch[i].gpio, false);
            if (!s_ch[i].timer) {
                char name[8];
                snprintf(name, sizeof(name), "led%c", 'r' + i);
                const esp_timer_create_args_t targs = {
                    .callback = &timer_cb,
                    .arg = &s_ch[i],
                    .dispatch_method = ESP_TIMER_TASK,
                    .name = name,
                };
                esp_timer_create(&targs, &s_ch[i].timer);
            }
        }
    }
}

void led_on_chan(led_channel_t ch)
{
    led_off_all();
    led_chan_t *c = &s_ch[(int)ch];
    if (c->timer) esp_timer_stop(c->timer);
    c->blinking = false;
    c->on_ms = c->off_ms = 0;
    c->state = true;
    apply_level(c->gpio, true);
    update_low_power_lock();
}

void led_off_chan(led_channel_t ch)
{
    led_chan_t *c = &s_ch[(int)ch];
    if (c->timer) esp_timer_stop(c->timer);
    c->blinking = false;
    c->on_ms = c->off_ms = 0;
    c->state = false;
    apply_level(c->gpio, false);
    update_low_power_lock();
}

void led_blink_chan(led_channel_t ch, uint32_t on_ms, uint32_t off_ms)
{
    led_off_all();
    led_chan_t *c = &s_ch[(int)ch];
    c->on_ms = on_ms;
    c->off_ms = off_ms;
    if (!c->timer || on_ms == 0 || off_ms == 0) {
        if (c->timer) esp_timer_stop(c->timer);
        c->blinking = false;
        apply_level(c->gpio, false);
        c->state = false;
        update_low_power_lock();
        return;
    }
    c->blinking = true;
    c->state = true;
    apply_level(c->gpio, true);
    esp_timer_stop(c->timer);
    esp_timer_start_once(c->timer, (uint64_t)on_ms * 1000ULL);
    update_low_power_lock();
}

void led_off_all(void)
{
    for (int i = 0; i < 3; ++i) {
        led_off_chan((led_channel_t)i);
    }
    update_low_power_lock();
}
