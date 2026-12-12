/* Minimal AT server implementation.
 * Uses UART0 (default console) to parse lines and respond.
 */
#include "at_server.h"
#include "driver/uart.h"
#include "driver/usb_serial_jtag.h"
#include "esp_vfs_usb_serial_jtag.h"
#include "esp_vfs_dev.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/event_groups.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_app_desc.h"
#include "dev_info.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_mac.h"
#include "esp_ping.h"
#include "led.h"
#include "audio_player.h"
#include "battery_charger.h"
#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/stat.h>
#include <stdarg.h>
#include <ctype.h>
#include <errno.h>
#include <netdb.h>
#include "ping/ping_sock.h"
#include "esp_netif.h"
#include "lwip/inet.h"

static const char *TAG = "AT_SRV";

#ifndef AT_HW_VERSION_STRING
#define AT_HW_VERSION_STRING "SOUNDBOX_V1.0"
#endif

typedef struct {
    uint32_t period_ms;
    int cycles;
    bool use_r;
    bool use_g;
    bool use_b;
} led_test_cfg_t;

static TaskHandle_t s_led_test_task = NULL;
static led_test_cfg_t s_led_test_cfg = {0};
static volatile bool s_led_test_stop = false;

static TaskHandle_t s_audio_test_task = NULL;
static volatile bool s_audio_test_stop = false;
static char s_audio_test_path[128] = {0};
static int s_audio_test_loops = 0;

static bool s_btn_test_enabled = false;

#define WIFI_TEST_BIT_SUCCESS BIT0
#define WIFI_TEST_BIT_FAIL    BIT1
#define WIFI_TEST_TIMEOUT_MS 10000

typedef struct {
    EventGroupHandle_t group;
    wifi_err_reason_t disconnect_reason;
} wifi_test_ctx_t;

static void wifi_test_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    wifi_test_ctx_t *ctx = (wifi_test_ctx_t *)arg;
    EventGroupHandle_t group = ctx ? ctx->group : NULL;
    if (!group) {
        return;
    }
    if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(group, WIFI_TEST_BIT_SUCCESS);
    } else if (event_base == WIFI_EVENT) {
        if (event_id == WIFI_EVENT_STA_CONNECTED) {
            xEventGroupSetBits(group, WIFI_TEST_BIT_SUCCESS);
        } else if (event_id == WIFI_EVENT_STA_DISCONNECTED) {
            if (ctx && event_data) {
                const wifi_event_sta_disconnected_t *disc = (const wifi_event_sta_disconnected_t *)event_data;
                ctx->disconnect_reason = disc->reason;
            }
            xEventGroupSetBits(group, WIFI_TEST_BIT_FAIL);
        }
    }
}

#define AT_FILE_ROOT        "/spiffs"
#define AT_MAX_OPEN_FILES   4
#define AT_MAX_PATH_LEN     160
#define AT_QFWRITE_MAX_LEN  (128 * 1024)

typedef struct {
    bool active;
    size_t expected;
    size_t received;
    FILE *fp;
} at_file_rx_state_t;
static at_file_rx_state_t s_file_rx_state = {0};

#ifndef AT_UART_NUM
#define AT_UART_NUM UART_NUM_0
#endif
#define AT_UART_BAUD 115200
#define AT_RX_BUF   256

static bool s_use_usb = false; // true => use USB Serial JTAG, false => UART

// 兼容：保留原常量但不再使用 SPIFFS 存储 SN
// #define SN_CFG_PATH "/spiffs/config/sn.cfg"

// Operation types: EXEC (AT+CMD), SET (AT+CMD=...), READ (AT+CMD?), TEST (AT+CMD=?)
typedef enum { AT_OP_EXEC, AT_OP_SET, AT_OP_READ, AT_OP_TEST } at_op_t;

// Unified print helpers
static void at_send(const char *s); // forward declaration
static void at_send_ok(void) { at_send("\r\nOK\r\n"); }
static void at_send_error(void) { at_send("\r\nERROR\r\n"); }

static void at_send_error_ret(int ret) { char buf[16]; snprintf(buf, sizeof(buf), "\r\nERROR(%d)\r\n", ret); at_send(buf); }
static void at_printf(const char *fmt, ...)
{
    char buf[192];
    va_list ap; va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    at_send(buf);
}

// 改为调用 NVS 的 dev_info 接口

// ---- Command handlers ----
static bool cmd_gmr(at_op_t op, int argc, char **argv)
{
    (void)argc; (void)argv;
    if (op != AT_OP_EXEC) { at_send_error(); return false; }
    const esp_app_desc_t *d = esp_app_get_description();
    if (d) at_printf("\r\n%s;%s\r\nOK\r\n", d->project_name, d->version); else at_send_ok();
    return true;
}

static bool cmd_rst(at_op_t op, int argc, char **argv)
{
    (void)argc; (void)argv;
    if (op != AT_OP_EXEC) { at_send_error(); return false; }
    at_send_ok();
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();
    return true;
}

static bool cmd_setsn(at_op_t op, int argc, char **argv)
{
    if (op != AT_OP_SET || argc < 1 || !argv[0] || !*argv[0]) { at_send_error(); return false; }
    if (appDevinfoSnSet(argv[0]) == ESP_OK) { at_send_ok(); return true; }
    at_send_error(); return false;
}

static bool cmd_getsn(at_op_t op, int argc, char **argv)
{
    (void)argc; (void)argv;
    if (!(op == AT_OP_EXEC || op == AT_OP_READ)) { at_send_error(); return false; }
    device_info_t info = {0};
    if (appDevinfoSnGet(&info) == ESP_OK && info.device_sn[0]) {
        at_printf("\r\n+SN:\"%s\"\r\nOK\r\n", info.device_sn); return true;
    }
    at_send_error(); return false;
}

static bool cmd_delsn(at_op_t op, int argc, char **argv)
{
    (void)argc; (void)argv;
    if (op != AT_OP_EXEC) { at_send_error(); return false; }
    if (appDevinfoSnErase() == ESP_OK) { at_send_ok(); return true; }
    at_send_error(); return false;
}

// AT+RSSI? 查询当前WiFi信号强度
static bool cmd_rssi(at_op_t op, int argc, char **argv)
{
    if (op != AT_OP_READ) { at_send_error(); return false; }
    wifi_ap_record_t ap_info = {0};
    esp_err_t err = esp_wifi_sta_get_ap_info(&ap_info);
    if (err == ESP_OK) {
        at_printf("\r\n+RSSI: %d\r\nOK\r\n", ap_info.rssi);
        return true;
    } else {
        at_send_error();
        return false;
    }
}

// AT+MACADDR=R,0 查询STA MAC地址
static bool cmd_macaddr(at_op_t op, int argc, char **argv)
{
    if (!(op == AT_OP_SET && argc >= 2 && argv[0][0] == 'R' && strcmp(argv[1], "0") == 0)) {
        at_send_error(); return false;
    }
    uint8_t mac[6] = {0};
    esp_err_t err = esp_read_mac(mac, ESP_MAC_WIFI_STA);
    if (err == ESP_OK) {
        at_printf("\r\n+MACADDR: %02x:%02x:%02x:%02x:%02x:%02x\r\nOK\r\n",
            mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        return true;
    } else {
        at_send_error();
        return false;
    }
}

static bool cmd_authid(at_op_t op, int argc, char **argv)
{
    (void)argc; (void)argv;
    if (op != AT_OP_READ && op != AT_OP_EXEC) {
        at_send_error();
        return false;
    }
    uint8_t mac[6] = {0};
    esp_err_t err = esp_efuse_mac_get_default(mac);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to read auth id (%s)", esp_err_to_name(err));
        at_send_error();
        return false;
    }
    at_printf("\r\n+AUTHID:\"%02X%02X%02X%02X%02X%02X\"\r\nOK\r\n",
              mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return true;
}


static bool ensure_parent_dirs(const char *path)
{
    if (!path || !*path) {
        return false;
    }
    char tmp[AT_MAX_PATH_LEN];
    size_t len = strlen(path);
    if (len >= sizeof(tmp)) {
        return false;
    }
    memcpy(tmp, path, len + 1);
    for (char *p = tmp + 1; *p; ++p) {
        if (*p == '/') {
            char saved = *p;
            *p = '\0';
            if (strcmp(tmp, AT_FILE_ROOT) == 0) {
                *p = saved;
                continue;
            }
            if (mkdir(tmp, 0775) < 0 && errno != EEXIST) {
                ESP_LOGE(TAG, "mkdir %s failed (%s)", tmp, strerror(errno));
                *p = saved;
                return false;
            }
            *p = saved;
        }
    }
    return true;
}

static bool normalize_at_path(const char *input, char *output, size_t out_size)
{
    if (!input || !output || out_size == 0) {
        return false;
    }
    const char *p = input;
    const char *colon = strchr(p, ':');
    if (colon) {
        p = colon + 1;
    }
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    char sanitized[AT_MAX_PATH_LEN] = {0};
    size_t idx = 0;
    for (; *p && idx < sizeof(sanitized) - 1; ++p) {
        char ch = *p;
        if (ch == '\\') {
            ch = '/';
        }
        sanitized[idx++] = ch;
    }
    sanitized[idx] = '\0';
    if (sanitized[0] == '\0') {
        return false;
    }
    if (strstr(sanitized, "..")) {
        ESP_LOGW(TAG, "Reject path with ..: %s", input);
        return false;
    }
    const char *start = sanitized;
    int written = 0;
    if (*start == '/') {
        written = snprintf(output, out_size, "%s", start);
    } else {
        written = snprintf(output, out_size, "%s/%s", AT_FILE_ROOT, start);
    }
    if (written <= 0 || (size_t)written >= out_size) {
        return false;
    }
    return true;
}

static void qfwrite_reset_state(void)
{
    s_file_rx_state.active = false;
    s_file_rx_state.expected = 0;
    s_file_rx_state.received = 0;
    s_file_rx_state.fp = NULL;
}

static bool cmd_qfopen(at_op_t op, int argc, char **argv)
{
    if (op != AT_OP_SET || argc < 2 || !argv[0]) {
        at_send_error();
        return false;
    }
    if (s_file_rx_state.active) {
        at_send_error();
        return false;
    }
    char full_path[AT_MAX_PATH_LEN];
    if (!normalize_at_path(argv[0], full_path, sizeof(full_path))) {
        at_send_error();
        return false;
    }
    int mode = atoi(argv[1]);
    struct stat st = {0};
    bool exists = false;
    if (stat(full_path, &st) == 0) {
        exists = true;
    } else if (errno == ENOENT) {
        exists = false;
    } else {
        ESP_LOGE(TAG, "stat failed for %s (%s)", full_path, strerror(errno));
        at_send_error();
        return false;
    }

    FILE *fp = NULL;
    switch (mode) {
    case 0: { // open or create, read/write
        if (!exists) {
            size_t root_len = strlen(AT_FILE_ROOT);
            if (strncmp(full_path, AT_FILE_ROOT, root_len) != 0) {
                if (!ensure_parent_dirs(full_path)) {
                    at_send_error();
                    return false;
                }
            }
            fp = fopen(full_path, "wb+");
        } else {
            fp = fopen(full_path, "rb+");
        }
        break;
    }
    case 1: { // create new, truncate existing
        if (exists) {
            if (unlink(full_path) != 0) {
                ESP_LOGE(TAG, "unlink %s failed (%s)", full_path, strerror(errno));
                at_send_error();
                return false;
            }
            exists = false;
        }
        size_t root_len = strlen(AT_FILE_ROOT);
        if (strncmp(full_path, AT_FILE_ROOT, root_len) == 0) {
            if (!ensure_parent_dirs(full_path)) {
                at_send_error();
                return false;
            }
        }
        fp = fopen(full_path, "wb+");
        break;
    }
    case 2: // read only, must exist
        if (!exists) {
            at_send_error();
            return false;
        }
        fp = fopen(full_path, "rb");
        break;
    default:
        at_send_error();
        return false;
    }
    if (!fp) {
        ESP_LOGE(TAG, "QFOPEN failed for %s (%s)", full_path, strerror(errno));
        at_send_error();
        return false;
    }
    at_printf("\r\n+QFOPEN: %d\r\n", (int)((intptr_t)fp));
    at_send_ok();
    return true;
}

static bool cmd_qfwrite(at_op_t op, int argc, char **argv)
{
    if (op != AT_OP_SET || argc < 2) {
        at_send_error();
        return false;
    }
    if (s_file_rx_state.active) {
        at_send_error();
        return false;
    }
    int handle = atoi(argv[0]);
    int length = atoi(argv[1]);
    if (length < 0 || length > AT_QFWRITE_MAX_LEN) {
        at_send_error();
        return false;
    }
    FILE *fp = (FILE *)(handle);
    if (length == 0) {
        at_printf("\r\n+QFWRITE: 0,0\r\n\r\nOK\r\n");
        return true;
    }
    s_file_rx_state.active = true;
    s_file_rx_state.expected = (size_t)length;
    s_file_rx_state.received = 0;
    s_file_rx_state.fp = fp;
    at_send("\r\nCONNECT\r\n");
    return true;
}

static bool cmd_qfclose(at_op_t op, int argc, char **argv)
{
    if (op != AT_OP_SET || argc < 1) {
        at_send_error();
        return false;
    }
    int handle = atoi(argv[0]);
    FILE *fp = (FILE *)(handle);
    if (!fp) {
        at_send_error();
        return false;
    }
    if (s_file_rx_state.active) {
        at_send_error();
        return false;
    }
    fclose(fp);
    qfwrite_reset_state();
    at_send_ok();
    return true;
}

static bool cmd_qfdelete(at_op_t op, int argc, char **argv)
{
    if (op != AT_OP_SET || argc < 1 || !argv[0]) {
        at_send_error();
        return false;
    }
    
    // 确保没有正在进行的文件接收操作
    if (s_file_rx_state.active) {
        at_send_error();
        return false;
    }
    
    char full_path[AT_MAX_PATH_LEN];
    if (!normalize_at_path(argv[0], full_path, sizeof(full_path))) {
        at_send_error();
        return false;
    }
    size_t root_len = strlen(AT_FILE_ROOT);
    if (strncmp(full_path, AT_FILE_ROOT, root_len) == 0) {
        if (!ensure_parent_dirs(full_path)) {
            at_send_error();
            return false;
        }
    }
    
    // 检查文件是否存在
    struct stat st = {0};
    if (stat(full_path, &st) != 0) {
        if (errno == ENOENT) {
            ESP_LOGW(TAG, "File not found: %s", full_path);
            at_send_error();
            return false;
        } else {
            ESP_LOGE(TAG, "stat failed for %s (%s)", full_path, strerror(errno));
            at_send_error();
            return false;
        }
    }
    
    // 检查是否为目录
    if (S_ISDIR(st.st_mode)) {
        ESP_LOGW(TAG, "Cannot delete directory: %s", full_path);
        at_send_error();
        return false;
    }
    
    // 删除文件
    if (unlink(full_path) != 0) {
        ESP_LOGE(TAG, "Failed to delete file %s (%s)", full_path, strerror(errno));
        at_send_error();
        return false;
    }
    
    ESP_LOGI(TAG, "File deleted: %s", full_path);
    at_send_ok();
    return true;
}

static void stop_led_test_task(void)
{
    if (s_led_test_task) {
        s_led_test_stop = true;
        while (s_led_test_task) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        s_led_test_stop = false;
    }
}

static void led_test_task(void *arg)
{
    (void)arg;
    led_test_cfg_t cfg = s_led_test_cfg;
    if (cfg.period_ms == 0) {
        cfg.period_ms = 200;
    }
    TickType_t period_ticks = pdMS_TO_TICKS(cfg.period_ms);
    if (period_ticks == 0) {
        period_ticks = 1;
    }
    int loop = 0;
    while (!s_led_test_stop && (cfg.cycles <= 0 || loop < cfg.cycles)) {
        if (cfg.use_r && !s_led_test_stop) {
            led_on_chan(LED_CH_R);
            vTaskDelay(period_ticks);
        }
        if (cfg.use_g && !s_led_test_stop) {
            led_on_chan(LED_CH_G);
            vTaskDelay(period_ticks);
        }
        if (cfg.use_b && !s_led_test_stop) {
            led_on_chan(LED_CH_B);
            vTaskDelay(period_ticks);
        }
        ++loop;
    }
    led_off_all();
    s_led_test_task = NULL;
    if (!s_led_test_stop) {
        at_printf("\r\n+PTLEDTEST:DONE\r\n");
    }
    s_led_test_stop = false;
    vTaskDelete(NULL);
}

static void stop_audio_test_task(void)
{
    if (s_audio_test_task) {
        s_audio_test_stop = true;
        audio_player_stop();
        while (s_audio_test_task) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        s_audio_test_stop = false;
    }
}

static void audio_test_task(void *arg)
{
    (void)arg;
    const int loops = s_audio_test_loops;
    int remaining = loops;
    bool aborted = false;
    do {
        if (s_audio_test_stop) {
            aborted = true;
            break;
        }
        esp_err_t ret = audio_player_play_sync(s_audio_test_path);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Audio test playback failed (%s)", esp_err_to_name(ret));
            at_printf("\r\n+PTAUDIOTEST:ERROR,%s\r\n", esp_err_to_name(ret));
            aborted = true;
            break;
        }
        if (loops > 0) {
            if (--remaining <= 0) {
                break;
            }
        }
    } while (!s_audio_test_stop);

    audio_player_stop();
    s_audio_test_task = NULL;
    bool notify = !aborted && !s_audio_test_stop;
    s_audio_test_stop = false;
    if (notify) {
        at_printf("\r\n+PTAUDIOTEST:DONE\r\n");
    }
    vTaskDelete(NULL);
}

bool at_server_button_test_enabled(void)
{
    return s_btn_test_enabled;
}

void at_server_button_event(sb_btn_id_t btn_id, sb_btn_evt_type_t evt_type)
{
    if (!s_btn_test_enabled) {
        return;
    }
    const char *evt_str = NULL;
    switch (evt_type) {
        case SB_BTN_EVT_PRESS:
            evt_str = "Press";
            break;
        case SB_BTN_EVT_RELEASE:
            evt_str = "Release";
            break;
        default:
            return; // only report press/release transitions
    }
    char *btn_name = "Unknown";
    switch (btn_id) {
        case SB_BTN_POWER:
            btn_name = "Power";
            break;
        case SB_BTN_VOLUP:
            btn_name = "Vol+";
            break;
        case SB_BTN_VOLDOWN:
            btn_name = "Vol-";
            break;
        case SB_BTN_FUNC:
            btn_name = "Func";
            break;
    }
    at_printf("\r\n+PTBTNTEST:%s,%s\r\n", btn_name, evt_str);
}

static bool resolve_host_ip(const char *host, ip_addr_t *addr)
{
    if (ipaddr_aton(host, addr)) {
        return true;
    }
    struct addrinfo hints = {
        .ai_family = AF_INET,
        .ai_socktype = SOCK_STREAM,
    };
    struct addrinfo *res = NULL;
    int err = getaddrinfo(host, NULL, &hints, &res);
    if (err != 0 || !res) {
        ESP_LOGE(TAG, "getaddrinfo failed for %s: %d", host, err);
        if (res) {
            freeaddrinfo(res);
        }
        return false;
    }
    struct sockaddr_in *addr4 = (struct sockaddr_in *)res->ai_addr;
    addr->type = IPADDR_TYPE_V4;
    addr->u_addr.ip4.addr = addr4->sin_addr.s_addr;
    freeaddrinfo(res);
    return true;
}

static bool cmd_fswver(at_op_t op, int argc, char **argv)
{
    (void)argc; (void)argv;
    if (op != AT_OP_EXEC) {
        at_send_error();
        return false;
    }
    const esp_app_desc_t *desc = esp_app_get_description();
    if (!desc) {
        at_send_error();
        return false;
    }

    const char *sdk_ver = NULL;
#ifdef SDK_VERSION
    sdk_ver = SDK_VERSION;
#endif
    if (!sdk_ver || !sdk_ver[0]) {
        sdk_ver = esp_get_idf_version();
    }

    const char *describe = desc->version;
    char git_from_desc[32] = {0};
    int commit_index = -1;
    if (describe && describe[0]) {
        const char *dash = strchr(describe, '-');
        if (dash) {
            const char *count_start = dash + 1;
            char count_buf[12] = {0};
            size_t count_len = 0;
            while (count_start[count_len] && isdigit((unsigned char)count_start[count_len]) && count_len < sizeof(count_buf) - 1) {
                ++count_len;
            }
            if (count_len > 0) {
                memcpy(count_buf, count_start, count_len);
                commit_index = atoi(count_buf);
            }
        }
        const char *g_pos = strstr(describe, "-g");
        if (g_pos && g_pos[1] == 'g') {
            ++g_pos; // advance to 'g'
            snprintf(git_from_desc, sizeof(git_from_desc), "%s", g_pos);
        }
    }

    char git_display[32] = {0};
    bool git_set = false;
#ifdef SOFTWARE_VERSOIN_GIT
    const char *macro_git = SOFTWARE_VERSOIN_GIT;
    if (macro_git && macro_git[0]) {
        snprintf(git_display, sizeof(git_display), "%s", macro_git);
        git_set = true;
    }
#endif
    if (!git_set && git_from_desc[0]) {
        snprintf(git_display, sizeof(git_display), "%s", git_from_desc);
        git_set = true;
    }
    if (!git_set) {
        snprintf(git_display, sizeof(git_display), "UNKNOWN");
    }

    const char *time_str = NULL;
#ifdef SOFTWARE_VERSOIN_TIME
    time_str = SOFTWARE_VERSOIN_TIME;
#endif
    char time_buf[40] = {0};
    if (!time_str || !time_str[0]) {
        if (desc->date[0] || desc->time[0]) {
            snprintf(time_buf, sizeof(time_buf), "%s %s", desc->date, desc->time);
            time_str = time_buf;
        } else {
            time_str = "UNKNOWN";
        }
    }

    char sw_display[32] = {0};
    bool sw_set = false;
    
    // 尝试从预编译的 ADF 版本信息获取 commit index
    // 可以在编译时通过 -DADF_COMMIT_INDEX=xxxx 传入
#ifdef ADF_COMMIT_INDEX
    snprintf(sw_display, sizeof(sw_display), "ZL10SVWO00G%04d", ADF_COMMIT_INDEX);
    sw_set = true;
#endif
    
#ifdef SOFTWARE_VERSION
    if (!sw_set) {
        const char *macro_sw = SOFTWARE_VERSION;
        const size_t sw_prefix_len = sizeof("ZL10SVWO00G") - 1;
        if (macro_sw && macro_sw[0] && strncmp(macro_sw, "ZL10SVWO00G", sw_prefix_len) == 0) {
            snprintf(sw_display, sizeof(sw_display), "%s", macro_sw);
            sw_set = true;
        }
    }
#endif
    if (!sw_set && commit_index >= 0) {
        snprintf(sw_display, sizeof(sw_display), "ZL10SVWO00G%04d", commit_index);
        sw_set = true;
    }
    if (!sw_set && describe && describe[0]) {
        snprintf(sw_display, sizeof(sw_display), "%s", describe);
        sw_set = true;
    }
    if (!sw_set) {
        snprintf(sw_display, sizeof(sw_display), "UNKNOWN");
    }

    char payload[256] = {0};
    snprintf(payload, sizeof(payload),
             "VER_SDK: %s\r\nVER_GIT: %s\r\nVER_TIME: %s\r\nVER_SW: %s\r\n",
             sdk_ver ? sdk_ver : "UNKNOWN",
             git_display,
             time_str,
             sw_display);

    at_send("\r\n+FSWVER:\r\n");
    at_send(payload);
    at_send("OK\r\n");
    return true;
}

static bool cmd_fhwver(at_op_t op, int argc, char **argv)
{
    (void)argc; (void)argv;
    if (op != AT_OP_READ && op != AT_OP_EXEC) {
        at_send_error();
        return false;
    }
    at_printf("\r\n+FHWVER:\"%s\"\r\nOK\r\n", AT_HW_VERSION_STRING);
    return true;
}

static bool cmd_ptledtest(at_op_t op, int argc, char **argv)
{
    if (op != AT_OP_SET || argc < 6) {
        at_send_error();
        return false;
    }
    int enable = atoi(argv[0]);
    if (!enable) {
        stop_led_test_task();
        led_off_all();
        at_send_ok();
        return true;
    }
    led_test_cfg_t cfg = {
        .period_ms = (uint32_t)strtoul(argv[1], NULL, 10),
        .use_r = atoi(argv[2]) != 0,
        .use_g = atoi(argv[3]) != 0,
        .use_b = atoi(argv[4]) != 0,
        .cycles = atoi(argv[5]),
    };
    if (!cfg.use_r && !cfg.use_g && !cfg.use_b) {
        cfg.use_r = cfg.use_g = cfg.use_b = true;
    }
    stop_led_test_task();
    s_led_test_cfg = cfg;
    s_led_test_stop = false;
    if (xTaskCreate(led_test_task, "led_test", 2048, NULL, 4, &s_led_test_task) != pdPASS) {
        ESP_LOGE(TAG, "Failed to create LED test task");
        s_led_test_task = NULL;
        at_send_error();
        return false;
    }
    at_send_ok();
    return true;
}

static bool cmd_ptrgbtest(at_op_t op, int argc, char **argv)
{
    if (op != AT_OP_SET || argc < 5) {
        at_send_error();
        return false;
    }
    int enable = atoi(argv[0]);
    stop_led_test_task();
    if (!enable) {
        led_off_all();
        at_send_ok();
        return true;
    }
    uint32_t hold_ms = (uint32_t)strtoul(argv[1], NULL, 10);
    bool show_r = atoi(argv[2]) != 0;
    bool show_g = atoi(argv[3]) != 0;
    bool show_b = atoi(argv[4]) != 0;
    if (!show_r && !show_g && !show_b) {
        show_r = show_g = show_b = true;
    }
    if (hold_ms == 0) {
        hold_ms = 200;
    }
    TickType_t delay_ticks = pdMS_TO_TICKS(hold_ms);
    if (show_r) {
        led_on_chan(LED_CH_R);
        vTaskDelay(delay_ticks);
    }
    if (show_g) {
        led_on_chan(LED_CH_G);
        vTaskDelay(delay_ticks);
    }
    if (show_b) {
        led_on_chan(LED_CH_B);
        vTaskDelay(delay_ticks);
    }
    led_off_all();
    at_send_ok();
    return true;
}

static bool cmd_ptaudiotest(at_op_t op, int argc, char **argv)
{
    if (op != AT_OP_SET || argc < 1) {
        at_send_error_ret(__LINE__);
        return false;
    }
    int enable = atoi(argv[0]);
    if (!enable) {
        stop_audio_test_task();
        at_send_ok();
        return true;
    }
    if (argc < 5 || !argv[1]) {
        ESP_LOGE(TAG, "Invalid PTAUDIOTEST params (%d) %s", argc, argv[1] ? argv[1] : "NULL");
        at_send_error_ret(__LINE__);
        return false;
    }
    int volume = atoi(argv[3]);
        if (volume <= 1 || volume > 200) {
        ESP_LOGE(TAG, "Invalid PTAUDIOTEST volume (%d)", volume);
        at_send_error_ret(__LINE__);
        return false;
    }
    const char *path = argv[1];
    size_t len = strlen(path);
    if (len >= sizeof(s_audio_test_path)) {
        at_send_error_ret(__LINE__);
        return false;
    }
    stop_audio_test_task();
    strcpy(s_audio_test_path, path);
    s_audio_test_loops = atoi(argv[4]);
    if (s_audio_test_loops < 0) {
        s_audio_test_loops = 0;
    }
    s_audio_test_stop = false;
    audio_player_set_softgain_percent(volume);
    if (xTaskCreate(audio_test_task, "audio_test", 4096, NULL, 4, &s_audio_test_task) != pdPASS) {
        ESP_LOGE(TAG, "Failed to create audio test task");
        s_audio_test_task = NULL;
        at_send_error_ret(__LINE__);
        return false;
    }
    at_send_ok();
    return true;
}

static bool cmd_ptbtntest(at_op_t op, int argc, char **argv)
{
    if (op != AT_OP_SET || argc < 1) {
        at_send_error();
        return false;
    }
    int enable = atoi(argv[0]);
    s_btn_test_enabled = (enable != 0);
    if (s_btn_test_enabled) {
        at_printf("\r\n+PTBTNTEST:READY\r\nOK\r\n");
    } else {
        at_send_ok();
    }
    return true;
}

static bool cmd_ptchargetest(at_op_t op, int argc, char **argv)
{
    if (op != AT_OP_SET || argc < 1) {
        at_send_error();
        return false;
    }
    if (atoi(argv[0]) == 0) {
        at_send_ok();
        return true;
    }
    bool charging = battery_is_charging();
    bool vbus = battery_is_vbus_plugged();
    int mv = battery_get_mv();
    int percent = battery_get_percent();
    at_printf("\r\n+PTCHARGETEST:%d,%d,%d,%d\r\nOK\r\n",
              charging ? 1 : 0,
              vbus ? 1 : 0,
              mv,
              percent);
    return true;
}

static bool cmd_wifitest(at_op_t op, int argc, char **argv)
{
    if (op != AT_OP_SET || argc < 2 || !argv[0]) {
        at_send_error();
        return false;
    }
    const char *ssid = argv[0];
    const char *password = argv[1] ? argv[1] : "";
    size_t ssid_len = strlen(ssid);
    size_t pwd_len = strlen(password);
    if (ssid_len == 0 || ssid_len >= sizeof(((wifi_config_t *)0)->sta.ssid) ||
        pwd_len >= sizeof(((wifi_config_t *)0)->sta.password)) {
        at_send_error();
        return false;
    }

    esp_err_t err = ESP_OK;
    bool success = false;
    bool wifi_available = false;
    bool wifi_initialized_here = false;
    bool wifi_started_here = false;
    bool event_loop_created_here = false;
    bool orig_cfg_valid = false;
    bool reconnect_after = false;
    bool test_started = false;
    wifi_config_t orig_cfg = {0};
    wifi_test_ctx_t ctx = {
        .group = NULL,
        .disconnect_reason = WIFI_REASON_UNSPECIFIED,
    };
    esp_event_handler_instance_t inst_ip = NULL;
    esp_event_handler_instance_t inst_conn = NULL;
    esp_event_handler_instance_t inst_disc = NULL;
    esp_netif_t *wifi_netif = NULL;

    err = esp_event_loop_create_default();
    if (err == ESP_OK) {
        event_loop_created_here = true;
    } else if (err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "Create event loop failed (%s)", esp_err_to_name(err));
        goto cleanup;
    }

    err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_netif_init failed (%s)", esp_err_to_name(err));
        goto cleanup;
    }
    wifi_netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!wifi_netif) {
        wifi_netif = esp_netif_create_default_wifi_sta();
        if (!wifi_netif) {
            ESP_LOGE(TAG, "Failed to create default WiFi STA netif");
            goto cleanup;
        }
    }

    wifi_mode_t mode = WIFI_MODE_NULL;
    err = esp_wifi_get_mode(&mode);
    if (err == ESP_ERR_WIFI_NOT_INIT) {
        wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
        err = esp_wifi_init(&cfg);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_wifi_init failed (%s)", esp_err_to_name(err));
            goto cleanup;
        }
        wifi_initialized_here = true;
        mode = WIFI_MODE_NULL;
    } else if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_get_mode failed (%s)", esp_err_to_name(err));
        goto cleanup;
    }
    wifi_available = true;

    if (!(mode & WIFI_MODE_STA)) {
        wifi_mode_t new_mode = (mode == WIFI_MODE_NULL) ? WIFI_MODE_STA : (wifi_mode_t)(mode | WIFI_MODE_STA);
        err = esp_wifi_set_mode(new_mode);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_wifi_set_mode failed (%s)", esp_err_to_name(err));
            goto cleanup;
        }
        mode = new_mode;
    }

    err = esp_wifi_start();
    if (err == ESP_OK) {
        wifi_started_here = true;
    } else if (err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_wifi_start failed (%s)", esp_err_to_name(err));
        goto cleanup;
    }

    err = esp_wifi_get_config(WIFI_IF_STA, &orig_cfg);
    if (err == ESP_OK) {
        orig_cfg_valid = true;
    } else {
        ESP_LOGE(TAG, "esp_wifi_get_config failed (%s)", esp_err_to_name(err));
        goto cleanup;
    }

    wifi_ap_record_t ap_record = {0};
    reconnect_after = (esp_wifi_sta_get_ap_info(&ap_record) == ESP_OK);

    ctx.group = xEventGroupCreate();
    if (!ctx.group) {
        ESP_LOGE(TAG, "Failed to allocate event group for WiFi test");
        goto cleanup;
    }

    err = esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_test_event_handler, &ctx, &inst_ip);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Register IP event handler failed (%s)", esp_err_to_name(err));
        goto cleanup;
    }
    err = esp_event_handler_instance_register(WIFI_EVENT, WIFI_EVENT_STA_CONNECTED, wifi_test_event_handler, &ctx, &inst_conn);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Register WiFi connect handler failed (%s)", esp_err_to_name(err));
        goto cleanup;
    }
    err = esp_event_handler_instance_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, wifi_test_event_handler, &ctx, &inst_disc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Register WiFi event handler failed (%s)", esp_err_to_name(err));
        goto cleanup;
    }

    wifi_config_t test_cfg = {0};
    strncpy((char *)test_cfg.sta.ssid, ssid, sizeof(test_cfg.sta.ssid) - 1);
    strncpy((char *)test_cfg.sta.password, password, sizeof(test_cfg.sta.password) - 1);
    test_cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    test_cfg.sta.pmf_cfg.capable = true;
    test_cfg.sta.pmf_cfg.required = false;

    xEventGroupClearBits(ctx.group, WIFI_TEST_BIT_SUCCESS | WIFI_TEST_BIT_FAIL);

    esp_wifi_disconnect();

    err = esp_wifi_set_config(WIFI_IF_STA, &test_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_set_config failed (%s)", esp_err_to_name(err));
        goto cleanup;
    }
    test_started = true;

    err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_connect failed (%s)", esp_err_to_name(err));
        goto cleanup;
    }

    TickType_t start_tick = xTaskGetTickCount();
    const TickType_t timeout_ticks = pdMS_TO_TICKS(WIFI_TEST_TIMEOUT_MS);
    const TickType_t wait_step = pdMS_TO_TICKS(2000);
    int retry_count = 0;

    while (!success) {
        TickType_t elapsed = xTaskGetTickCount() - start_tick;
        if (elapsed >= timeout_ticks) {
            ESP_LOGW(TAG, "WiFi test timed out");
            break;
        }
        TickType_t remaining = timeout_ticks - elapsed;
        TickType_t wait_ticks = remaining < wait_step ? remaining : wait_step;
        EventBits_t bits = xEventGroupWaitBits(ctx.group,
                                              WIFI_TEST_BIT_SUCCESS | WIFI_TEST_BIT_FAIL,
                                              pdTRUE,
                                              pdFALSE,
                                              wait_ticks);
        if (bits & WIFI_TEST_BIT_SUCCESS) {
            success = true;
            break;
        }
        if (bits & WIFI_TEST_BIT_FAIL) {
            ESP_LOGW(TAG, "WiFi test disconnect (reason=%d)", ctx.disconnect_reason);
            if (++retry_count >= 3) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(200));
            xEventGroupClearBits(ctx.group, WIFI_TEST_BIT_SUCCESS | WIFI_TEST_BIT_FAIL);
            err = esp_wifi_connect();
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "esp_wifi_connect retry failed (%s)", esp_err_to_name(err));
                break;
            }
        }
    }

    if (success) {
        at_send_ok();
        return true;
    }

    at_send_error();
    return false;

cleanup:
    if (inst_ip) {
        esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, inst_ip);
    }
    if (inst_conn) {
        esp_event_handler_instance_unregister(WIFI_EVENT, WIFI_EVENT_STA_CONNECTED, inst_conn);
    }
    if (inst_disc) {
        esp_event_handler_instance_unregister(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, inst_disc);
    }
    if (ctx.group) {
        vEventGroupDelete(ctx.group);
        ctx.group = NULL;
    }

    if (wifi_available) {
        if (test_started || reconnect_after) {
            esp_wifi_disconnect();
        }
        if (orig_cfg_valid) {
            esp_wifi_set_config(WIFI_IF_STA, &orig_cfg);
        }
        if (reconnect_after) {
            esp_wifi_connect();
        } else if (wifi_started_here) {
            esp_wifi_stop();
        }
    }

    if (wifi_initialized_here) {
        esp_wifi_deinit();
    }
    if (event_loop_created_here) {
        esp_event_loop_delete_default();
    }

    if (success) {
        at_send_ok();
        return true;
    }

    at_send_error();
    return false;
}

typedef struct {
    SemaphoreHandle_t done;
} ping_ctx_t;

static void ping_on_success(esp_ping_handle_t hdl, void *args)
{
    (void)args;
    uint32_t elapsed_time = 0;
    uint32_t recv_len = 0;
    uint8_t ttl = 0;
    uint16_t seqno = 0;
    ip_addr_t target_addr = {0};
    esp_ping_get_profile(hdl, ESP_PING_PROF_TIMEGAP, &elapsed_time, sizeof(elapsed_time));
    esp_ping_get_profile(hdl, ESP_PING_PROF_SIZE, &recv_len, sizeof(recv_len));
    esp_ping_get_profile(hdl, ESP_PING_PROF_TTL, &ttl, sizeof(ttl));
    esp_ping_get_profile(hdl, ESP_PING_PROF_SEQNO, &seqno, sizeof(seqno));
    esp_ping_get_profile(hdl, ESP_PING_PROF_IPADDR, &target_addr, sizeof(target_addr));
    const char *ip_str = ipaddr_ntoa(&target_addr);
    at_printf("\r\n+PING: %lu bytes from %s: icmp_seq=%u ttl=%u time=%.2f ms\r\n",
              (unsigned long)recv_len,
              ip_str ? ip_str : "?",
              (unsigned)seqno,
              (unsigned)ttl,
              elapsed_time / 1000.0f);
}

static void ping_on_timeout(esp_ping_handle_t hdl, void *args)
{
    (void)hdl; (void)args;
    at_printf("\r\n+PING: timeout\r\n");
}

static void ping_on_end(esp_ping_handle_t hdl, void *args)
{
    (void)hdl;
    ping_ctx_t *ctx = (ping_ctx_t *)args;
    if (ctx && ctx->done) {
        xSemaphoreGive(ctx->done);
    }
}

static bool cmd_ping(at_op_t op, int argc, char **argv)
{
    if (op != AT_OP_SET || argc < 1 || !argv[0]) {
        at_send_error();
        return false;
    }
    ip_addr_t target = {0};
    if (!resolve_host_ip(argv[0], &target)) {
        at_send_error();
        return false;
    }
    ping_ctx_t ctx = {
        .done = xSemaphoreCreateBinary(),
    };
    if (!ctx.done) {
        at_send_error();
        return false;
    }
    esp_ping_config_t config = ESP_PING_DEFAULT_CONFIG();
    config.target_addr = target;
    config.count = 4;
    config.interval_ms = 100;
    /* Dat ro rang, khong de mac dinh cua ESP_PING_DEFAULT_CONFIG() (1000ms):
     * wait_ms ben duoi can biet dung gia tri nay de tinh du thoi gian cho
     * truong hop khong nhan duoc phan hoi nao ca - xem giai thich chi tiet o
     * wifi_tcp_ping_round() trong wifi_tcp.c (bug thuc te da gap: xoa session
     * qua som trong khi task ping noi bo van con chay do gay use-after-free,
     * hien ra thanh mot crash o cho khac hoan toan). */
    config.timeout_ms = 1000;
    esp_ping_callbacks_t cbs = {
        .cb_args = &ctx,
        .on_ping_success = ping_on_success,
        .on_ping_timeout = ping_on_timeout,
        .on_ping_end = ping_on_end,
    };
    esp_ping_handle_t handle = NULL;
    esp_err_t err = esp_ping_new_session(&config, &cbs, &handle);
    if (err != ESP_OK) {
        vSemaphoreDelete(ctx.done);
        at_send_error();
        return false;
    }
    esp_ping_start(handle);
    /* Worst case (khong nhan phan hoi nao): moi goi chiem het timeout_ms
     * truoc khi chuyen sang goi ke tiep - PHAI cho du khoang nay truoc khi
     * xoa session, neu khong se xoa trong luc task ping van con dang chay. */
    uint32_t wait_ms = config.count * (config.timeout_ms + config.interval_ms) + 3000;
    if (xSemaphoreTake(ctx.done, pdMS_TO_TICKS(wait_ms)) != pdTRUE) {
        ESP_LOGW(TAG, "Ping wait timeout, waiting a bit more before cleanup");
        esp_ping_stop(handle);
        xSemaphoreTake(ctx.done, pdMS_TO_TICKS(config.timeout_ms + 500));
    }
    esp_ping_stop(handle);
    esp_ping_delete_session(handle);
    vSemaphoreDelete(ctx.done);
    at_send_ok();
    return true;
}

typedef struct {
    const char *name;                    // Uppercase name without AT+
    bool (*handler)(at_op_t, int, char**);
    const char *help;                    // Short help line
} at_cmd_t;

static bool cmd_help(at_op_t op, int argc, char **argv);

static const at_cmd_t s_cmds[] = {
    { "GMR",   cmd_gmr,   "Get version" },
    { "RST",   cmd_rst,   "Restart device" },
    { "SETSN", cmd_setsn, "Set SN: AT+SETSN=\"XXX\"" },
    { "GETSN", cmd_getsn, "Get SN" },
    { "DELSN", cmd_delsn, "Delete SN" },
    { "HELP",  cmd_help,  "List commands" },
    { "RSSI",  cmd_rssi,  "Query WiFi RSSI: AT+RSSI?" },
    { "MACADDR", cmd_macaddr, "Query MAC: AT+MACADDR=R,0" },
    { "AUTHID", cmd_authid, "Query CPU ID: AT+AUTHID?" },
    { "QFOPEN", cmd_qfopen, "Open file: AT+QFOPEN=\"path\",mode" },
    { "QFWRITE", cmd_qfwrite, "Write file: AT+QFWRITE=handle,length" },
    { "QFCLOSE", cmd_qfclose, "Close file: AT+QFCLOSE=handle" },
    { "QFDELETE", cmd_qfdelete, "Delete file: AT+QFDELETE=\"path\"" },
    { "FSWVER", cmd_fswver, "Get firmware version: AT+FSWVER" },
    { "FHWVER", cmd_fhwver, "Get hardware version: AT+FHWVER" },
    { "PTLEDTEST", cmd_ptledtest, "LED sweep: AT+PTLEDTEST=enable,period,r,g,b,cycles" },
    { "PTRGBTEST", cmd_ptrgbtest, "Show RGB channels: AT+PTRGBTEST=enable,hold_ms,r,g,b" },
    { "PTAUDIOTEST", cmd_ptaudiotest, "Loop audio: AT+PTAUDIOTEST=1,\"path\",...,loops" },
    { "PTBTNTEST", cmd_ptbtntest, "Button monitor: AT+PTBTNTEST=1" },
    { "PTCHARGETEST", cmd_ptchargetest, "Charge status: AT+PTCHARGETEST=1" },
    { "WIFITEST", cmd_wifitest, "WiFi connect test: AT+WIFITEST=\"ssid\",\"pwd\"" },
    { "PING", cmd_ping, "Ping host: AT+PING=host" },
};

static bool cmd_help(at_op_t op, int argc, char **argv)
{
    (void)argc; (void)argv;
    if (op != AT_OP_EXEC && op != AT_OP_READ) { at_send_error(); return false; }
    at_send("\r\nCommands:\r\n");
    for (size_t i = 0; i < sizeof(s_cmds)/sizeof(s_cmds[0]); ++i) {
        at_printf("  AT+%s%s%s\r\n", s_cmds[i].name, s_cmds[i].help?" - ":"", s_cmds[i].help?s_cmds[i].help:"");
    }
    at_send("OK\r\n");
    return true;
}

static void at_uart_init(void)
{
    static bool inited = false;
    if (inited) return;
    // 如果启用了 USB Serial/JTAG 作为日志输出 (Kconfig: CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG) 则直接复用系统已注册的 console，不再重复调用 *use_driver()，避免递归 write -> log -> write
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    s_use_usb = true;
    ESP_LOGI(TAG, "AT server using USB Serial JTAG (existing console)");
#else
    s_use_usb = false;
#endif
    if (!s_use_usb) {
        uart_config_t cfg = {
            .baud_rate = AT_UART_BAUD,
            .data_bits = UART_DATA_8_BITS,
            .parity = UART_PARITY_DISABLE,
            .stop_bits = UART_STOP_BITS_1,
            .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
            .source_clk = UART_SCLK_DEFAULT,
        };
        uart_driver_install(AT_UART_NUM, AT_RX_BUF * 2, 0, 0, NULL, 0);
        uart_param_config(AT_UART_NUM, &cfg);
        // 默认日志 UART0，可复用，无需改引脚
        ESP_LOGI(TAG, "AT server using UART%d", AT_UART_NUM);
    }
    inited = true;
}

static void at_send(const char *s)
{
    size_t len = strlen(s);
    if (s_use_usb) {
        // 只能用 VFS write，不能用 usb_serial_jtag_write_bytes，否则驱动未初始化
        (void)write(STDOUT_FILENO, s, len);
    } else {
        uart_write_bytes(AT_UART_NUM, s, len);
    }
}

static void at_handle_line(char *line)
{
    // Trim spaces and CR/LF
    size_t len = strlen(line);
    while (len && (line[len-1]=='\r' || line[len-1]=='\n' || line[len-1]==' ' || line[len-1]=='\t')) line[--len]=0;
    while (*line==' ' || *line=='\t') line++;
    if (!*line) return; // ignore empty

    // Basic 'AT' health check
    if (strcasecmp(line, "AT") == 0) { at_send_ok(); return; }

    // Must start with AT+
    if (!(line[0]=='A' || line[0]=='a') || !(line[1]=='T' || line[1]=='t') || line[2] != '+') { at_send_error(); return; }
    char *p = line + 3;
    // Extract command name until =, ?, or end
    char cmd[24]; int ci=0;
    while (*p && *p!='=' && *p!='?' && *p!='\r' && *p!='\n') {
        if (!isalnum((unsigned char)*p) && *p!='_') break;
        if (ci < (int)sizeof(cmd)-1) cmd[ci++] = toupper((unsigned char)*p);
        p++;
    }
    cmd[ci] = '\0';
    // Determine op type
    at_op_t op = AT_OP_EXEC;
    if (*p == '=') { p++; if (*p=='?') { op = AT_OP_TEST; p++; } else op = AT_OP_SET; }
    else if (*p == '?') { op = AT_OP_READ; p++; }

    // Tokenize args for SET: CSV with quotes
    char *argv[8]; int argc = 0; memset(argv, 0, sizeof(argv));
    if (op == AT_OP_SET) {
        while (*p) {
            while (*p==' '||*p=='\t'||*p==',') p++;
            if (!*p) break;
            if (*p=='"') {
                p++; char *start = p; char *out = p;
                while (*p && *p!='"' && *p!='\r' && *p!='\n') {
                    if (*p=='\\' && p[1]) { *out++ = p[1]; p+=2; }
                    else { *out++ = *p++; }
                }
                char end_ch = *p;
                *out='\0';
                if (end_ch=='"') {
                    p++;
                }
                argv[argc++] = start; if (argc >= 8) break;
            } else {
                char *start = p; while (*p && *p!=',' && *p!='\r' && *p!='\n') p++; if (*p) { *p='\0'; p++; }
                argv[argc++] = start; if (argc >= 8) break;
            }
        }
    }

    // Dispatch command via registry
    for (size_t i = 0; i < sizeof(s_cmds)/sizeof(s_cmds[0]); ++i) {
        if (strcmp(cmd, s_cmds[i].name) == 0) {
            s_cmds[i].handler(op, argc, argv);
            return;
        }
    }
    at_send_error();
}

static void at_task(void *arg)
{
    at_uart_init();
    char line[AT_RX_BUF];
    int pos = 0;
    UBaseType_t warn_mark = 200; // 阈值
    while (1) {
        uint8_t c;
        int r;
        if (s_use_usb) {
            // 非阻塞读取 100ms
            r = read(STDIN_FILENO, &c, 1);
            if (r < 0) { vTaskDelay(pdMS_TO_TICKS(50)); continue; }
        } else {
            r = uart_read_bytes(AT_UART_NUM, &c, 1, pdMS_TO_TICKS(100));
        }
        if (r == 1) {
            if (s_file_rx_state.active) {
                FILE *fp = s_file_rx_state.fp;
                if (!fp) {
                    ESP_LOGE(TAG, "QFWRITE state lost file handle");
                    qfwrite_reset_state();
                    at_send("\r\nERROR\r\n");
                    pos = 0;
                    continue;
                }
                if (fwrite(&c, 1, 1, fp) != 1) {
                    ESP_LOGE(TAG, "File write failed (%s)", strerror(errno));
                    size_t expect = s_file_rx_state.expected;
                    size_t received = s_file_rx_state.received;
                    fflush(fp);
                    qfwrite_reset_state();
                    at_printf("\r\n+QFWRITE: %u,%u\r\n\r\nERROR\r\n",
                              (unsigned)expect, (unsigned)received);
                    pos = 0;
                    continue;
                }
                s_file_rx_state.received++;
                if (s_file_rx_state.received >= s_file_rx_state.expected) {
                    fflush(fp);
                    size_t expect = s_file_rx_state.expected;
                    size_t received = s_file_rx_state.received;
                    qfwrite_reset_state();
                    at_printf("\r\n+QFWRITE: %u,%u\r\n\r\nOK\r\n",
                              (unsigned)expect, (unsigned)received);
                    pos = 0;
                }
                continue;
            }
            if (c == '\n' || c == '\r') {
                if (pos > 0) {
                    line[pos] = 0;
                    at_handle_line(line);
                    // 监视剩余栈
                    UBaseType_t watermark = uxTaskGetStackHighWaterMark(NULL);
                    if (watermark < warn_mark) {
                        ESP_LOGW(TAG, "Low stack watermark: %lu bytes", (unsigned long)(watermark * sizeof(StackType_t)));
                        // 只警告一次较低阈值，然后降低下一阈值避免刷屏
                        if (warn_mark > 64) warn_mark /= 2;
                    }
                    pos = 0;
                }
            } else if (pos < (int)sizeof(line)-1) {
                line[pos++] = (char)c;
            } else { // overflow -> reset
                pos = 0;
            }
        }
    }
}

void at_server_start(void)
{
    // 增大栈以避免 snprintf / 日志等带来的溢出
    const int stack_size = 4096; // bytes
    xTaskCreate(at_task, "at_srv", stack_size, NULL, 3, NULL);
}
