#include <stdio.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "lvgl.h"
#include "ui.h"
#include "lcd_port.h"
#include "my_wifi.h"
#include "app_time.h"
#include "claude_usage.h"
#include "app_ui.h"

static const char *TAG = "app_ui";

/* Palette of the SquareLine design */
#define COL_GREEN   0x6BBF7A
#define COL_AMBER   0xE8B04B
#define COL_RED     0xD9534F
#define COL_BRAND   0xD97757
#define COL_MUTED   0x9C9A92
#define COL_GREY    0x6E6C65

#define MIN_PASS_LEN    8      /* WPA2 passphrase: 8..63 characters (or 64 hex digits) */
#define BACK_DELAY_MS   1200   /* how long "Connected" stays up before returning to Main */
#define POLL_PERIOD_MS  200
#define TICK_PERIOD_MS  1000   /* clock + relative "Reset in" texts */
#define STALE_AFTER_S   360    /* usage older than this (3 missed polls) is flagged STALE */

/* ------------------------------------------------------------------ */
/*  State (ui_task only)                                                */
/* ------------------------------------------------------------------ */

static my_wifi_ap_t s_aps[MY_WIFI_SCAN_MAX];   /* what the dropdown currently lists */
static size_t       s_ap_n;
static uint32_t     s_seq_seen;
static uint32_t     s_scan_seq_seen;
static bool         s_auto_opened;             /* Wi-Fi setup was opened once because nothing is saved */
static bool         s_waiting;                 /* my_wifi_connect() in flight */
static char         s_pending_ssid[33];
static char         s_fail[96];                /* message of the last failed attempt, "" = none */

static my_wifi_status_t s_wifi;                /* latest snapshots, redrawn by tick_cb */
static claude_usage_t   s_usage;
static uint32_t         s_usage_seq_seen;

/* ------------------------------------------------------------------ */
/*  Small helpers: touch the widget only when something changed, so an */
/*  idle screen costs no redraw.                                        */
/* ------------------------------------------------------------------ */

static void set_text(lv_obj_t *label, const char *text)
{
    if (strcmp(lv_label_get_text(label), text) != 0) lv_label_set_text(label, text);
}

static void set_dot(lv_obj_t *dot, uint32_t color)
{
    const lv_color_t c = lv_color_hex(color);
    if (lv_color_eq(lv_obj_get_style_bg_color(dot, LV_PART_MAIN), c)) return;
    lv_obj_set_style_bg_color(dot, c, LV_PART_MAIN | LV_STATE_DEFAULT);
}

static void set_text_color(lv_obj_t *label, uint32_t color)
{
    const lv_color_t c = lv_color_hex(color);
    if (lv_color_eq(lv_obj_get_style_text_color(label, LV_PART_MAIN), c)) return;
    lv_obj_set_style_text_color(label, c, LV_PART_MAIN | LV_STATE_DEFAULT);
}

static void set_badge(const char *text)
{
    if (text) {
        set_text(ui_lblStale, text);
        if (lv_obj_has_flag(ui_lblStale, LV_OBJ_FLAG_HIDDEN)) lv_obj_remove_flag(ui_lblStale, LV_OBJ_FLAG_HIDDEN);
    } else if (!lv_obj_has_flag(ui_lblStale, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(ui_lblStale, LV_OBJ_FLAG_HIDDEN);
    }
}

/* ------------------------------------------------------------------ */
/*  Main screen                                                         */
/* ------------------------------------------------------------------ */

static lv_obj_t *const *hour_bars(size_t *n)
{
    static lv_obj_t *const *bars;
    static lv_obj_t *arr[24];
    arr[0] = ui_barH00;  arr[1] = ui_barH01;  arr[2] = ui_barH02;  arr[3] = ui_barH03;
    arr[4] = ui_barH04;  arr[5] = ui_barH05;  arr[6] = ui_barH06;  arr[7] = ui_barH07;
    arr[8] = ui_barH08;  arr[9] = ui_barH09;  arr[10] = ui_barH10; arr[11] = ui_barH11;
    arr[12] = ui_barH12; arr[13] = ui_barH13; arr[14] = ui_barH14; arr[15] = ui_barH15;
    arr[16] = ui_barH16; arr[17] = ui_barH17; arr[18] = ui_barH18; arr[19] = ui_barH19;
    arr[20] = ui_barH20; arr[21] = ui_barH21; arr[22] = ui_barH22; arr[23] = ui_barH23;
    bars = arr;
    *n = 24;
    return bars;
}

/* SquareLine leaves demo numbers in the widgets ("35%", "1.24M", bars...). Replace them with
   neutral placeholders until real data arrives. */
static void clear_placeholders(void)
{
    lv_arc_set_value(ui_arcSession, 0);
    lv_arc_set_value(ui_arcWeek, 0);
    lv_label_set_text(ui_lblSessionPct, "--");
    lv_label_set_text(ui_lblWeekPct, "--");
    lv_label_set_text(ui_lblSessionReset, "Waiting for data");
    lv_label_set_text(ui_lblWeekReset, "Waiting for data");
    lv_label_set_text(ui_lblClock, "--:--");

    /* Token counts only come from the PC bridge (the Anthropic usage endpoint reports limits only). */
    lv_label_set_text(ui_lblTodayTokens, "--");
    lv_label_set_text(ui_lblTodaySub, "Needs the PC bridge");
    size_t n;
    lv_obj_t *const *bars = hour_bars(&n);
    for (size_t i = 0; i < n; i++) {
        lv_bar_set_value(bars[i], 0, LV_ANIM_OFF);
        lv_bar_set_start_value(bars[i], 0, LV_ANIM_OFF);
    }
}

static void fmt_reset_in(char *out, size_t n, int64_t reset, int64_t now)
{
    if (reset == 0) {
        snprintf(out, n, "No active session");
        return;
    }
    int64_t s = reset - now;
    if (s <= 0) {
        snprintf(out, n, "Resetting...");
        return;
    }
    const int d = (int)(s / 86400), h = (int)(s % 86400 / 3600), m = (int)(s % 3600 / 60);
    if (d > 0)      snprintf(out, n, "Reset in %dd %dh", d, h);
    else if (h > 0) snprintf(out, n, "Reset in %dh %02dm", h, m);
    else            snprintf(out, n, "Reset in %dm", m ? m : 1);
}

static uint32_t usage_color(float pct)
{
    return pct >= 90 ? COL_RED : (pct >= 75 ? COL_AMBER : COL_BRAND);
}

static void set_arc_color(lv_obj_t *arc, uint32_t color)
{
    const lv_color_t c = lv_color_hex(color);
    if (lv_color_eq(lv_obj_get_style_arc_color(arc, LV_PART_INDICATOR), c)) return;
    lv_obj_set_style_arc_color(arc, c, LV_PART_INDICATOR | LV_STATE_DEFAULT);
}

static void fmt_tokens(char *out, size_t n, int64_t t)
{
    if (t >= 1000000000)    snprintf(out, n, "%.2fB", (double)t / 1e9);
    else if (t >= 1000000)  snprintf(out, n, "%.2fM", (double)t / 1e6);
    else if (t >= 1000)     snprintf(out, n, "%.0fK", (double)t / 1e3);
    else                    snprintf(out, n, "%d", (int)t);
}

static void refresh_today_view(void)
{
    char buf[32];
    fmt_tokens(buf, sizeof(buf), s_usage.today_tokens);
    set_text(ui_lblTodayTokens, buf);
    snprintf(buf, sizeof(buf), "%u msgs", (unsigned)s_usage.today_msgs);
    set_text(ui_lblTodaySub, buf);

    /* Bars are scaled to the busiest hour of the day. */
    uint32_t peak = 1;
    for (int i = 0; i < 24; i++) if (s_usage.hours[i] > peak) peak = s_usage.hours[i];
    size_t n;
    lv_obj_t *const *bars = hour_bars(&n);
    for (size_t i = 0; i < n && i < 24; i++) {
        const uint32_t h = s_usage.hours[i];
        lv_bar_set_value(bars[i], h ? (int32_t)(1 + (uint64_t)h * 99 / peak) : 0, LV_ANIM_OFF);
    }
}

static void refresh_usage_view(void)
{
    const int64_t now = app_time_now();
    char buf[32];

    if (s_usage.plan[0]) set_text(ui_lblPlan, s_usage.plan);
    if (s_usage.has_today) refresh_today_view();
    if (!s_usage.has_limits) return;

    lv_arc_set_value(ui_arcSession, (int32_t)(s_usage.five_pct + 0.5f));
    snprintf(buf, sizeof(buf), "%d%%", (int)(s_usage.five_pct + 0.5f));
    set_text(ui_lblSessionPct, buf);
    set_arc_color(ui_arcSession, usage_color(s_usage.five_pct));
    fmt_reset_in(buf, sizeof(buf), s_usage.five_reset, now);
    set_text(ui_lblSessionReset, buf);

    lv_arc_set_value(ui_arcWeek, (int32_t)(s_usage.week_pct + 0.5f));
    snprintf(buf, sizeof(buf), "%d%%", (int)(s_usage.week_pct + 0.5f));
    set_text(ui_lblWeekPct, buf);
    set_arc_color(ui_arcWeek, usage_color(s_usage.week_pct));
    if (s_usage.week_reset) {
        const time_t t = (time_t)s_usage.week_reset;
        struct tm tm;
        localtime_r(&t, &tm);
        strftime(buf, sizeof(buf), "Resets %a %H:%M", &tm);
    } else {
        snprintf(buf, sizeof(buf), "No limit window");
    }
    set_text(ui_lblWeekReset, buf);
}

static void refresh_clock(void)
{
    char buf[8] = "--:--";
    if (app_time_valid()) {
        const time_t t = time(NULL);
        struct tm tm;
        localtime_r(&t, &tm);
        strftime(buf, sizeof(buf), "%H:%M", &tm);
    }
    set_text(ui_lblClock, buf);
}

/* The dot and the badge next to the clock summarise Wi-Fi first, then the usage feed. */
static void refresh_main(void)
{
    uint32_t dot = COL_GREY;
    const char *badge = NULL;

    switch (s_wifi.state) {
    case MY_WIFI_CONNECTING:     dot = COL_AMBER; badge = "WIFI...";  break;
    case MY_WIFI_RETRYING:       dot = COL_RED;   badge = "NO WIFI";  break;
    case MY_WIFI_NO_CREDENTIALS: dot = COL_RED;   badge = "SET WIFI"; break;
    case MY_WIFI_CONNECTED:
        dot = COL_GREEN;
        if (s_usage.err == CLAUDE_AUTH || s_usage.err == CLAUDE_NO_TOKEN) {
            dot = COL_AMBER; badge = "TOKEN";
        } else if (!s_usage.has_data) {
            dot = COL_AMBER; badge = s_usage.err == CLAUDE_OK ? "LOADING" : "NO DATA";
        } else if (app_time_valid() && app_time_now() - s_usage.fetched_at > STALE_AFTER_S) {
            dot = COL_AMBER; badge = "STALE";
        }
        break;
    default: break;
    }

    set_dot(ui_dotLive, dot);
    set_badge(badge);
}

/* ------------------------------------------------------------------ */
/*  Wi-Fi setup screen                                                  */
/* ------------------------------------------------------------------ */

static void set_status(const char *text, uint32_t color)
{
    set_text(ui_lblWifiStatus, text);
    set_text_color(ui_lblWifiStatus, color);
}

static void refresh_setup(const my_wifi_status_t *st)
{
    char buf[112];
    uint32_t color = COL_MUTED;

    if (s_waiting) {
        snprintf(buf, sizeof(buf), "Connecting to %s...", s_pending_ssid);
        color = COL_AMBER;
    } else if (s_fail[0]) {
        snprintf(buf, sizeof(buf), "%s", s_fail);
        color = COL_RED;
    } else {
        switch (st->state) {
        case MY_WIFI_CONNECTED:
            snprintf(buf, sizeof(buf), "Connected to %s   %u.%u.%u.%u   %d dBm", st->ssid,
                     (unsigned)(st->ip & 0xFF), (unsigned)((st->ip >> 8) & 0xFF),
                     (unsigned)((st->ip >> 16) & 0xFF), (unsigned)((st->ip >> 24) & 0xFF), st->rssi);
            color = COL_GREEN;
            break;
        case MY_WIFI_CONNECTING:
            snprintf(buf, sizeof(buf), "Connecting to %s...", st->ssid);
            color = COL_AMBER;
            break;
        case MY_WIFI_RETRYING:
            snprintf(buf, sizeof(buf), st->err == MY_WIFI_ERR_AUTH
                                           ? "Wrong password for %s - retrying"
                                           : "%s not reachable - retrying automatically",
                     st->ssid);
            color = COL_AMBER;
            break;
        case MY_WIFI_NO_CREDENTIALS:
            snprintf(buf, sizeof(buf), "Choose your Wi-Fi network and enter the password");
            break;
        default:
            snprintf(buf, sizeof(buf), "Starting Wi-Fi...");
            break;
        }
    }
    set_status(buf, color);

    uint32_t dot = COL_BRAND;
    if (s_waiting || st->state == MY_WIFI_CONNECTING) dot = COL_AMBER;
    else if (s_fail[0] || st->state == MY_WIFI_RETRYING) dot = COL_RED;
    else if (st->state == MY_WIFI_CONNECTED) dot = COL_GREEN;
    set_dot(ui_dotWifi, dot);

    if (st->scanning) {
        lv_obj_add_state(ui_btnWifiScan, LV_STATE_DISABLED);
        set_text(ui_btnWifiScanLabel, "Scanning...");
    } else {
        lv_obj_remove_state(ui_btnWifiScan, LV_STATE_DISABLED);
        set_text(ui_btnWifiScanLabel, "Scan");
    }
}

static void rebuild_dropdown(const my_wifi_status_t *st)
{
    s_ap_n = my_wifi_get_scan_results(s_aps, MY_WIFI_SCAN_MAX);
    if (s_ap_n == 0) {
        lv_dropdown_set_options(ui_ddWifiSsid, "No networks found - tap Scan");
        return;
    }

    char opts[MY_WIFI_SCAN_MAX * 48];
    size_t pos = 0;
    uint32_t sel = 0;
    opts[0] = '\0';
    for (size_t i = 0; i < s_ap_n; i++) {
        const int w = snprintf(opts + pos, sizeof(opts) - pos, "%s%s (%d dBm)", i ? "\n" : "",
                               s_aps[i].ssid, s_aps[i].rssi);
        if (w < 0 || (size_t)w >= sizeof(opts) - pos) {   /* does not fit: list what we have */
            opts[pos] = '\0';
            s_ap_n = i;
            break;
        }
        pos += (size_t)w;
        if (st->state == MY_WIFI_CONNECTED && strcmp(s_aps[i].ssid, st->ssid) == 0) sel = (uint32_t)i;
    }
    lv_dropdown_set_options(ui_ddWifiSsid, opts);
    lv_dropdown_set_selected(ui_ddWifiSsid, sel);
}

static void request_scan(void)
{
    if (my_wifi_scan() != ESP_OK) ESP_LOGW(TAG, "scan request failed");
}

static void open_setup(void)
{
    if (lv_screen_active() == ui_WifiSetup) return;
    s_fail[0] = '\0';
    lv_textarea_set_text(ui_taWifiPass, "");
    lv_keyboard_set_textarea(ui_Keyboard1, ui_taWifiPass);
    lv_screen_load(ui_WifiSetup);
    request_scan();
}

static void back_timer_cb(lv_timer_t *t)
{
    LV_UNUSED(t);
    if (lv_screen_active() == ui_WifiSetup) lv_screen_load(ui_Main);
}

static void do_connect(void)
{
    if (s_waiting) return;

    if (s_ap_n == 0) {
        snprintf(s_fail, sizeof(s_fail), "No network selected - tap Scan first");
        refresh_setup(&s_wifi);
        return;
    }
    uint32_t sel = lv_dropdown_get_selected(ui_ddWifiSsid);
    if (sel >= s_ap_n) sel = 0;
    const my_wifi_ap_t *ap = &s_aps[sel];
    const char *pass = lv_textarea_get_text(ui_taWifiPass);

    s_fail[0] = '\0';
    if (ap->secure && pass[0] == '\0' && !my_wifi_is_saved(ap->ssid)) {
        snprintf(s_fail, sizeof(s_fail), "Enter the password for %s", ap->ssid);
    } else if (ap->secure && pass[0] != '\0' && strlen(pass) < MIN_PASS_LEN) {
        snprintf(s_fail, sizeof(s_fail), "Password needs at least %d characters", MIN_PASS_LEN);
    } else if (my_wifi_connect(ap->ssid, ap->secure ? pass : "") != ESP_OK) {
        snprintf(s_fail, sizeof(s_fail), "Could not start connecting - try again");
    } else {
        s_waiting = true;
        snprintf(s_pending_ssid, sizeof(s_pending_ssid), "%s", ap->ssid);
        lv_obj_add_state(ui_btnWifiConnect, LV_STATE_DISABLED);
    }

    my_wifi_get_status(&s_wifi);
    refresh_setup(&s_wifi);
}

static void on_trial_done(const my_wifi_status_t *st)
{
    s_waiting = false;
    lv_obj_remove_state(ui_btnWifiConnect, LV_STATE_DISABLED);

    switch (st->trial_err) {
    case MY_WIFI_ERR_NONE:
        s_fail[0] = '\0';
        lv_textarea_set_text(ui_taWifiPass, "");
        lv_timer_set_repeat_count(lv_timer_create(back_timer_cb, BACK_DELAY_MS, NULL), 1);
        break;
    case MY_WIFI_ERR_AUTH:
        snprintf(s_fail, sizeof(s_fail), "Wrong password - check it and try again");
        break;
    case MY_WIFI_ERR_NO_AP:
        snprintf(s_fail, sizeof(s_fail), "%s not found - move closer and tap Scan", s_pending_ssid);
        break;
    default:
        snprintf(s_fail, sizeof(s_fail), "Could not connect to %s - try again", s_pending_ssid);
        break;
    }
}

/* ------------------------------------------------------------------ */
/*  Timers                                                              */
/* ------------------------------------------------------------------ */

/* Every POLL_PERIOD_MS: pick up changes reported by my_wifi / claude_usage. */
static void poll_cb(lv_timer_t *t)
{
    LV_UNUSED(t);
    bool main_dirty = false;

    my_wifi_status_t st;
    my_wifi_get_status(&st);
    if (st.seq != s_seq_seen) {
        s_seq_seen = st.seq;
        s_wifi = st;

        if (st.scan_seq != s_scan_seq_seen) {
            s_scan_seq_seen = st.scan_seq;
            rebuild_dropdown(&st);
        }
        if (s_waiting && st.trial_done) on_trial_done(&st);

        /* First start with nothing saved: take the user straight to the setup screen. */
        if (!s_auto_opened && st.state == MY_WIFI_NO_CREDENTIALS) {
            s_auto_opened = true;
            open_setup();
        }
        refresh_setup(&st);
        main_dirty = true;
    }

    claude_usage_t u;
    claude_usage_get(&u);
    if (u.seq != s_usage_seq_seen) {
        s_usage_seq_seen = u.seq;
        s_usage = u;
        main_dirty = true;
    }

    if (main_dirty) {
        refresh_usage_view();
        refresh_main();
    }
}

/* Every second: things that change with time alone. */
static void tick_cb(lv_timer_t *t)
{
    LV_UNUSED(t);
    refresh_clock();
    refresh_usage_view();
    refresh_main();
}

/* ------------------------------------------------------------------ */
/*  Events                                                              */
/* ------------------------------------------------------------------ */

static void top_bar_cb(lv_event_t *e)   { LV_UNUSED(e); open_setup(); }
static void back_cb(lv_event_t *e)      { LV_UNUSED(e); lv_screen_load(ui_Main); }
static void scan_cb(lv_event_t *e)      { LV_UNUSED(e); request_scan(); }
static void connect_cb(lv_event_t *e)   { LV_UNUSED(e); do_connect(); }

static void keyboard_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_READY) do_connect();   /* the keyboard's OK key */
}

static void ssid_changed_cb(lv_event_t *e)
{
    LV_UNUSED(e);
    lv_textarea_set_text(ui_taWifiPass, "");   /* the old password belongs to another network */
    s_fail[0] = '\0';
}

static void hook_events(void)
{
    /* Tapping anywhere on the Main top bar (brand, plan, status dot, clock) opens Wi-Fi setup. */
    const uint32_t n = lv_obj_get_child_count(ui_pnlTop);
    for (uint32_t i = 0; i < n; i++) lv_obj_add_flag(lv_obj_get_child(ui_pnlTop, (int32_t)i), LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_event_cb(ui_pnlTop, top_bar_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_add_event_cb(ui_btnWifiBack, back_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(ui_btnWifiScan, scan_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(ui_btnWifiConnect, connect_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(ui_Keyboard1, keyboard_cb, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(ui_ddWifiSsid, ssid_changed_cb, LV_EVENT_VALUE_CHANGED, NULL);

    lv_keyboard_set_textarea(ui_Keyboard1, ui_taWifiPass);
    lv_obj_set_width(ui_lblWifiStatus, 448);   /* wrap long messages instead of running off-screen */
}

/* ================================================================== */
/*  ui_task (Core 1, priority 2)                                       */
/* ================================================================== */

static void ui_task(void *arg)
{
    LV_UNUSED(arg);
    if (lcd_port_init() != ESP_OK) {
        ESP_LOGE(TAG, "Display init failed!");
        vTaskDelete(NULL);
    }

    ui_init();
    clear_placeholders();
    hook_events();
    lv_timer_create(poll_cb, POLL_PERIOD_MS, NULL);
    lv_timer_create(tick_cb, TICK_PERIOD_MS, NULL);

    lv_mem_monitor_t mon;
    lv_mem_monitor(&mon);
    ESP_LOGI(TAG, "UI ready, LVGL heap %u%% used (%u KB free)", (unsigned)mon.used_pct,
             (unsigned)(mon.free_size / 1024));

    for (;;) {
        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

void app_ui_start(void)
{
    xTaskCreatePinnedToCore(ui_task, "ui_task", 12288, NULL, 2, NULL, 1);
}
