#include "wifi_tcp.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include "cJSON.h"
#include "ap_web_config.h"
#include "audio_PlayMP3.h"
#include "audio_player.h"
#include "esp_mac.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ping.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "ping/ping_sock.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "dhcpserver/dhcpserver.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "power_ctrl.h"
#include "soundbox_audio_res.h"
#include "wifi_service.h"
#include "data_login.h"
#include "app_process.h"

#define WIFI_TCP_PROV_TASK_STACK       4096
#define WIFI_TCP_PROV_TASK_PRIO        5
#define WIFI_TCP_PROV_INITIAL_WAIT_MS  3000
#define WIFI_TCP_PROV_RETRY_WAIT_MS    1000
#define WIFI_TCP_PROV_RETRY_MAX        120
#define WIFI_TCP_PROV_IO_TIMEOUT_SEC   5
#define WIFI_TCP_PROV_RX_BUF_SIZE      512
#define WIFI_TCP_PROV_STA_SETTLE_MS    1000
#define WIFI_TCP_PROV_AP_IP            "192.168.10.1"
#define WIFI_TCP_PROV_AP_NETMASK       "255.255.255.0"
#define WIFI_TCP_PROV_LEASE_START      "192.168.10.2"
#define WIFI_TCP_PROV_LEASE_END        "192.168.10.20"
#define WIFI_TCP_CTRL_QUEUE_LEN        8
#define WIFI_TCP_CTRL_TASK_STACK       4096
#define WIFI_TCP_CTRL_TASK_PRIO        5
#define WIFI_TCP_SERVICE_TASK_STACK    4096
#define WIFI_TCP_SERVICE_TASK_PRIO     5
#define WIFI_TCP_SERVICE_TIMEOUT_SEC   180
#define WIFI_TCP_CONNECTED_BIT         BIT0
#define WIFI_TCP_DEVICE_SN_MAX_LEN     31
#define WIFI_TCP_STA_DISCONNECT_MAX_RETRY 30
#define WIFI_TCP_STA_RETRY_DELAY_MS 4000
#define WIFI_TCP_STA_CONNECT_TOTAL_TIMEOUT_MS 45000
#define WIFI_TCP_BOOT_RECONNECT_RETRY_MS 30000
#define WIFI_TCP_PING_TARGET_IP           "8.8.8.8"
#define WIFI_TCP_PING_SUCCESS_COUNT       4
#define WIFI_TCP_PING_INTERVAL_MS         300
#define WIFI_TCP_PING_TIMEOUT_MS          1000
#define WIFI_TCP_PING_ROUND_TIMEOUT_MS \
    (WIFI_TCP_PING_SUCCESS_COUNT * (WIFI_TCP_PING_TIMEOUT_MS + WIFI_TCP_PING_INTERVAL_MS) + 3000)
#define WIFI_TCP_INTERNET_CHECK_TOTAL_MS  45000
#define WIFI_TCP_NET_CHECK_TASK_STACK     4096
#define WIFI_TCP_NET_CHECK_TASK_PRIO      4

static const char *TAG = "WIFI_TCP";
static portMUX_TYPE s_prov_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile uint32_t s_net_check_epoch = 0;

typedef struct {
    esp_wifi_setting_handle_t setting;
    esp_netif_t *ap_netif;
    TaskHandle_t task;
    int socket_fd;
    bool stop_requested;
    char ap_ssid[33];
    char ap_password[65];
    char app_host[16];
    uint16_t app_port;
    uint8_t ap_channel;
    wifi_tcp_credentials_cb_t credentials_cb;
    void *credentials_ctx;
} wifi_tcp_prov_ctx_t;

static wifi_tcp_prov_ctx_t *s_prov_ctx;

typedef enum {
    WIFI_TCP_STATE_IDLE = 0,
    WIFI_TCP_STATE_PLAY_BOOT_AUDIO,
    WIFI_TCP_STATE_WAIT_CREDENTIALS,
    WIFI_TCP_STATE_PLAY_CONNECTING_AUDIO,
    WIFI_TCP_STATE_CONNECTING_STA,
    WIFI_TCP_STATE_CONNECTED,
    WIFI_TCP_STATE_FAILED,
} wifi_tcp_state_t;

typedef enum {
    WIFI_TCP_EVENT_START = 0,
    WIFI_TCP_EVENT_STOP,
    WIFI_TCP_EVENT_CREDENTIALS_RECEIVED,
    WIFI_TCP_EVENT_STA_GOT_IP,
    WIFI_TCP_EVENT_STA_DISCONNECTED,
    WIFI_TCP_EVENT_STA_RETRY_CONNECT,
    WIFI_TCP_EVENT_STA_CONNECT_TIMEOUT,
    WIFI_TCP_EVENT_BOOT_RECONNECT_RETRY,
    WIFI_TCP_EVENT_INTERNET_OK,      // ping 8.8.8.8 thanh cong -> moi tinh la ket noi xong
    WIFI_TCP_EVENT_INTERNET_FAILED,  // het 45s khong ping duoc -> di duong give_up
    WIFI_TCP_EVENT_ABORT,            // ghep noi that bai -> ngat han STA, khong auto-retry
    WIFI_TCP_EVENT_TIMEOUT,
    WIFI_TCP_EVENT_FAILED,
} wifi_tcp_event_type_t;

typedef struct {
    wifi_tcp_event_type_t type;
    bool has_wifi_cfg;
    wifi_config_t wifi_cfg;
} wifi_tcp_event_t;

typedef struct {
    periph_service_handle_t service;
    esp_wifi_setting_handle_t provisioning_setting;
    int provisioning_index;
    QueueHandle_t event_queue;
    TaskHandle_t controller_task;
    TaskHandle_t service_task;
    EventGroupHandle_t connection_events;
    esp_timer_handle_t sta_retry_timer;
    esp_timer_handle_t sta_connect_timeout_timer;
    esp_timer_handle_t boot_reconnect_retry_timer;
    wifi_tcp_state_t state;
    bool ready;
    bool provisioning;
    /* true tu luc prv_service_connect_saved_wifi()/prv_service_connect_flash_wifi()
     * bat dau (boot-reconnect toi SSID da luu), false ngay khi GOT_IP lan dau
     * hoac nguoi dung chuyen sang ghep noi thu cong qua app (WIFI_TCP_EVENT_START/
     * CREDENTIALS_RECEIVED) - xem WIFI_TCP_BOOT_RECONNECT_RETRY_MS o tren. */
    bool boot_reconnect_mode;
    bool boot_reconnect_fail_announced;
    uint8_t sta_disconnect_retry;
    char device_sn[WIFI_TCP_DEVICE_SN_MAX_LEN + 1];
} wifi_tcp_service_ctx_t;

static portMUX_TYPE s_service_lock = portMUX_INITIALIZER_UNLOCKED;
static wifi_tcp_service_ctx_t s_service_ctx = {
    .provisioning_index = -1,
    .state = WIFI_TCP_STATE_IDLE,
};

static bool prv_prov_should_stop(wifi_tcp_prov_ctx_t *ctx)
{
    bool stop;

    taskENTER_CRITICAL(&s_prov_lock);
    stop = ctx->stop_requested;
    taskEXIT_CRITICAL(&s_prov_lock);
    return stop;
}

static void prv_prov_set_socket(wifi_tcp_prov_ctx_t *ctx, int fd)
{
    taskENTER_CRITICAL(&s_prov_lock);
    ctx->socket_fd = fd;
    taskEXIT_CRITICAL(&s_prov_lock);
}

static void prv_prov_close_socket(wifi_tcp_prov_ctx_t *ctx, int *fd)
{
    if (!fd || *fd < 0) {
        return;
    }

    taskENTER_CRITICAL(&s_prov_lock);
    if (ctx->socket_fd == *fd) {
        ctx->socket_fd = -1;
    }
    taskEXIT_CRITICAL(&s_prov_lock);

    shutdown(*fd, SHUT_RDWR);
    close(*fd);
    *fd = -1;
}

static esp_err_t prv_prov_parse_credentials(const char *json,
                                            wifi_config_t *wifi_cfg)
{
    cJSON *root = NULL;
    cJSON *ssid = NULL;
    cJSON *pass = NULL;
    cJSON *connectivity_type = NULL;
    cJSON *device_id = NULL;
    size_t ssid_len;
    size_t pass_len;

    if (!json || !wifi_cfg) {
        return ESP_ERR_INVALID_ARG;
    }

    root = cJSON_Parse(json);
    if (!root) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    ssid = cJSON_GetObjectItemCaseSensitive(root, "SSID");
    if (!cJSON_IsString(ssid)) {
        ssid = cJSON_GetObjectItemCaseSensitive(root, "ssid");
    }
    pass = cJSON_GetObjectItemCaseSensitive(root, "PASS");
    if (!cJSON_IsString(pass)) {
        pass = cJSON_GetObjectItemCaseSensitive(root, "Password");
    }
    if (!cJSON_IsString(pass)) {
        pass = cJSON_GetObjectItemCaseSensitive(root, "password");
    }
    connectivity_type = cJSON_GetObjectItemCaseSensitive(root, "connectivityType");
    device_id = cJSON_GetObjectItemCaseSensitive(root, "deviceID");

    if (!cJSON_IsString(ssid) || !ssid->valuestring || ssid->valuestring[0] == '\0') {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_RESPONSE;
    }

    ssid_len = strlen(ssid->valuestring);
    pass_len = (cJSON_IsString(pass) && pass->valuestring) ? strlen(pass->valuestring) : 0;
    if (ssid_len >= sizeof(wifi_cfg->sta.ssid) ||
        pass_len >= sizeof(wifi_cfg->sta.password)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_SIZE;
    }

    memset(wifi_cfg, 0, sizeof(*wifi_cfg));
    memcpy(wifi_cfg->sta.ssid, ssid->valuestring, ssid_len);
    if (pass_len > 0) {
        memcpy(wifi_cfg->sta.password, pass->valuestring, pass_len);
        wifi_cfg->sta.threshold.authmode = WIFI_AUTH_WPA_PSK;
    } else {
        wifi_cfg->sta.threshold.authmode = WIFI_AUTH_OPEN;
    }

    ESP_LOGI(TAG, "App credentials received: SSID=%s, PASS=%s, connectivityType=%s, deviceID=%s",
             (char *)wifi_cfg->sta.ssid,
             (char *)wifi_cfg->sta.password,
             cJSON_IsString(connectivity_type) && connectivity_type->valuestring
                 ? connectivity_type->valuestring : "",
             cJSON_IsString(device_id) && device_id->valuestring
                 ? device_id->valuestring : "");

    cJSON_Delete(root);
    return ESP_OK;
}

static esp_err_t prv_prov_exchange_once(wifi_tcp_prov_ctx_t *ctx,
                                        wifi_config_t *wifi_cfg)
{
    int fd = -1;
    int received;
    size_t total = 0;
    size_t hello_len = strlen(WIFI_TCP_PROVISION_HELLO);
    size_t sent = 0;
    char rx_buf[WIFI_TCP_PROV_RX_BUF_SIZE] = {0};
    struct sockaddr_in server = {0};
    struct timeval timeout = {
        .tv_sec = WIFI_TCP_PROV_IO_TIMEOUT_SEC,
        .tv_usec = 0,
    };
    esp_err_t err = ESP_FAIL;

    fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        return ESP_FAIL;
    }
    prv_prov_set_socket(ctx, fd);

    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

    server.sin_family = AF_INET;
    server.sin_port = htons(ctx->app_port);
    if (inet_pton(AF_INET, ctx->app_host, &server.sin_addr) != 1) {
        err = ESP_ERR_INVALID_ARG;
        goto exit;
    }

    /* connect() blocking mac dinh KHONG bi rang buoc boi SO_SNDTIMEO/
     * SO_RCVTIMEO o tren (2 option do chi ap dung cho send()/recv()). Neu
     * chua co ai lang nghe tai dia chi dich (dien thoai chua join AP xong),
     * connect() co the block hang chuc giay theo co che SYN-retry noi bo cua
     * lwIP, khien moi lan thu chiem gan het ngan sach 180s cua ca phien pair.
     * Chuyen fd sang non-blocking + dung select() de ep dung timeout that,
     * bang dung WIFI_TCP_PROV_IO_TIMEOUT_SEC nhu send()/recv() phia duoi. */
    int fd_flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fd_flags | O_NONBLOCK);

    int conn_ret = connect(fd, (struct sockaddr *)&server, sizeof(server));
    if (conn_ret != 0 && errno != EINPROGRESS) {
        goto exit;
    }
    if (conn_ret != 0) {
        fd_set wfds;
        struct timeval conn_timeout = {
            .tv_sec = WIFI_TCP_PROV_IO_TIMEOUT_SEC,
            .tv_usec = 0,
        };
        FD_ZERO(&wfds);
        FD_SET(fd, &wfds);
        if (select(fd + 1, NULL, &wfds, NULL, &conn_timeout) <= 0) {
            goto exit;   // timeout hoac loi cho socket writable
        }
        int so_err = 0;
        socklen_t so_err_len = sizeof(so_err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_err_len) != 0 ||
            so_err != 0) {
            goto exit;
        }
    }
    fcntl(fd, F_SETFL, fd_flags);   // tra ve blocking cho send()/recv() phia sau

    ESP_LOGI(TAG, "Connected to phone app %s:%u", ctx->app_host,
             (unsigned)ctx->app_port);

    while (sent < hello_len) {
        int ret = send(fd, WIFI_TCP_PROVISION_HELLO + sent, hello_len - sent, 0);
        if (ret <= 0) {
            goto exit;
        }
        sent += (size_t)ret;
    }
    ESP_LOGI(TAG, "Sent app request: %s", WIFI_TCP_PROVISION_HELLO);

    while (total < sizeof(rx_buf) - 1 && !prv_prov_should_stop(ctx)) {
        received = recv(fd, rx_buf + total, sizeof(rx_buf) - 1 - total, 0);
        if (received <= 0) {
            goto exit;
        }
        total += (size_t)received;
        rx_buf[total] = '\0';

        err = prv_prov_parse_credentials(rx_buf, wifi_cfg);
        if (err == ESP_OK) {
            break;
        }
        if (strchr(rx_buf, '}') != NULL) {
            goto exit;
        }
    }

exit:
    prv_prov_close_socket(ctx, &fd);
    return err;
}

static void prv_prov_task(void *arg)
{
    wifi_tcp_prov_ctx_t *ctx = (wifi_tcp_prov_ctx_t *)arg;
    wifi_config_t wifi_cfg;
    bool credentials_delivered = false;

    ESP_LOGI(TAG, "SoftAP ready; wait %d ms for phone app",
             WIFI_TCP_PROV_INITIAL_WAIT_MS);
    vTaskDelay(pdMS_TO_TICKS(WIFI_TCP_PROV_INITIAL_WAIT_MS));

    for (int attempt = 1;
         attempt <= WIFI_TCP_PROV_RETRY_MAX && !prv_prov_should_stop(ctx);
         ++attempt) {
        ESP_LOGI(TAG, "Phone TCP connect attempt %d/%d to %s:%u",
                 attempt, WIFI_TCP_PROV_RETRY_MAX, ctx->app_host,
                 (unsigned)ctx->app_port);

        if (prv_prov_exchange_once(ctx, &wifi_cfg) == ESP_OK) {
            if (!prv_prov_should_stop(ctx) && ctx->setting) {
                /*============================= DAV Test APP Wifi TCP ===================================*/
                esp_err_t deliver_err;

                if (ctx->credentials_cb) {
                    deliver_err = ctx->credentials_cb(&wifi_cfg,
                                                      ctx->credentials_ctx);
                } else {
                    deliver_err = wifi_tcp_provisioning_apply_credentials(
                        ctx->setting, &wifi_cfg);
                }

                if (deliver_err == ESP_OK) {
                    credentials_delivered = true;
                    ESP_LOGI(TAG, "Credentials delivered to provisioning controller");
                } else {
                    ESP_LOGE(TAG, "Cannot deliver credentials: %s",
                             esp_err_to_name(deliver_err));
                }
                /*================================================================*/
            }
            break;
        }

        if (attempt < WIFI_TCP_PROV_RETRY_MAX && !prv_prov_should_stop(ctx)) {
            vTaskDelay(pdMS_TO_TICKS(WIFI_TCP_PROV_RETRY_WAIT_MS));
        }
    }

    if (!credentials_delivered && !prv_prov_should_stop(ctx)) {
        ESP_LOGE(TAG, "Phone TCP provisioning failed after %d attempts",
                 WIFI_TCP_PROV_RETRY_MAX);
    }

    taskENTER_CRITICAL(&s_prov_lock);
    ctx->socket_fd = -1;
    ctx->task = NULL;
    taskEXIT_CRITICAL(&s_prov_lock);
    vTaskDelete(NULL);
}

static esp_err_t prv_prov_configure_ap_netif(wifi_tcp_prov_ctx_t *ctx)
{
    esp_netif_ip_info_t ip_info = {0};
    dhcps_lease_t lease = {
        .enable = true,
    };
    esp_err_t err;

    ctx->ap_netif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    if (!ctx->ap_netif) {
        ctx->ap_netif = esp_netif_create_default_wifi_ap();
    }
    if (!ctx->ap_netif) {
        return ESP_FAIL;
    }

    if (esp_netif_str_to_ip4(WIFI_TCP_PROV_AP_IP, &ip_info.ip) != ESP_OK ||
        esp_netif_str_to_ip4(WIFI_TCP_PROV_AP_IP, &ip_info.gw) != ESP_OK ||
        esp_netif_str_to_ip4(WIFI_TCP_PROV_AP_NETMASK, &ip_info.netmask) != ESP_OK) {
        return ESP_ERR_INVALID_ARG;
    }
    ip4addr_aton(WIFI_TCP_PROV_LEASE_START, &lease.start_ip);
    ip4addr_aton(WIFI_TCP_PROV_LEASE_END, &lease.end_ip);

    err = esp_netif_dhcps_stop(ctx->ap_netif);
    if (err != ESP_OK && err != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) {
        ESP_LOGW(TAG, "Cannot stop SoftAP DHCP server: %s", esp_err_to_name(err));
    }
    err = esp_netif_set_ip_info(ctx->ap_netif, &ip_info);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_netif_dhcps_option(ctx->ap_netif, ESP_NETIF_OP_SET,
                                ESP_NETIF_REQUESTED_IP_ADDRESS,
                                &lease, sizeof(lease));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Cannot set SoftAP DHCP lease range: %s", esp_err_to_name(err));
    }
    err = esp_netif_dhcps_start(ctx->ap_netif);
    if (err != ESP_OK && err != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED) {
        return err;
    }

    ESP_LOGI(TAG, "SoftAP network: %s/24, phone app: %s:%u",
             WIFI_TCP_PROV_AP_IP, ctx->app_host, (unsigned)ctx->app_port);
    return ESP_OK;
}

static esp_err_t prv_prov_start(esp_wifi_setting_handle_t setting)
{
    wifi_tcp_prov_ctx_t *ctx = esp_wifi_setting_get_data(setting);
    wifi_config_t ap_cfg = {0};
    size_t password_len;
    BaseType_t created;
    esp_err_t err;

    if (!ctx) {
        return ESP_ERR_INVALID_ARG;
    }

    taskENTER_CRITICAL(&s_prov_lock);
    if (ctx->task != NULL) {
        taskEXIT_CRITICAL(&s_prov_lock);
        return ESP_ERR_INVALID_STATE;
    }
    ctx->stop_requested = false;
    taskEXIT_CRITICAL(&s_prov_lock);

    err = prv_prov_configure_ap_netif(ctx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SoftAP network configuration failed: %s", esp_err_to_name(err));
        return err;
    }

    memcpy(ap_cfg.ap.ssid, ctx->ap_ssid, strlen(ctx->ap_ssid));
    ap_cfg.ap.ssid_len = strlen(ctx->ap_ssid);
    ap_cfg.ap.channel = ctx->ap_channel;
    ap_cfg.ap.max_connection = 4;
    password_len = strlen(ctx->ap_password);
    if (password_len >= 8) {
        memcpy(ap_cfg.ap.password, ctx->ap_password, password_len);
        ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    } else {
        ap_cfg.ap.authmode = WIFI_AUTH_OPEN;
    }

    err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_wifi_set_config(WIFI_IF_AP, &ap_cfg);
    if (err != ESP_OK) {
        return err;
    }

    created = xTaskCreate(prv_prov_task, "wifi_tcp_prov",
                          WIFI_TCP_PROV_TASK_STACK, ctx,
                          WIFI_TCP_PROV_TASK_PRIO, &ctx->task);
    if (created != pdPASS) {
        ctx->task = NULL;
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "TCP provisioning SoftAP started: %s", ctx->ap_ssid);
    return ESP_OK;
}

static esp_err_t prv_prov_stop(esp_wifi_setting_handle_t setting)
{
    wifi_tcp_prov_ctx_t *ctx = esp_wifi_setting_get_data(setting);
    int socket_fd;

    if (!ctx) {
        return ESP_ERR_INVALID_ARG;
    }

    taskENTER_CRITICAL(&s_prov_lock);
    ctx->stop_requested = true;
    socket_fd = ctx->socket_fd;
    taskEXIT_CRITICAL(&s_prov_lock);

    if (socket_fd >= 0) {
        shutdown(socket_fd, SHUT_RDWR);
    }

    wifi_mode_t mode = WIFI_MODE_NULL;
    if (esp_wifi_get_mode(&mode) == ESP_OK &&
        (mode == WIFI_MODE_AP || mode == WIFI_MODE_APSTA)) {
        esp_wifi_set_mode(WIFI_MODE_STA);
    }
    return ESP_OK;
}

static esp_err_t prv_prov_teardown(esp_wifi_setting_handle_t setting,
                                   wifi_config_t *wifi_cfg)
{
    (void)wifi_cfg;
    return prv_prov_stop(setting);
}

esp_err_t wifi_tcp_provisioning_apply_credentials(
    esp_wifi_setting_handle_t setting,
    const wifi_config_t *wifi_cfg)
{
    wifi_tcp_prov_ctx_t *ctx;
    esp_err_t err;

    if (!setting || !wifi_cfg || wifi_cfg->sta.ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    ctx = esp_wifi_setting_get_data(setting);
    if (!ctx) {
        return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGI(TAG, "Stopping SoftAP before STA connect");
    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Cannot switch AP -> STA: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "SoftAP stopped; wait %d ms before connecting SSID=%s",
             WIFI_TCP_PROV_STA_SETTLE_MS, (char *)wifi_cfg->sta.ssid);
    vTaskDelay(pdMS_TO_TICKS(WIFI_TCP_PROV_STA_SETTLE_MS));

    ESP_LOGI(TAG, "Request STA connection: SSID=%s, PASS=%s",
             (char *)wifi_cfg->sta.ssid,
             (char *)wifi_cfg->sta.password);
    return esp_wifi_setting_info_notify(setting, (wifi_config_t *)wifi_cfg);
}

esp_wifi_setting_handle_t wifi_tcp_provisioning_create(
    const wifi_tcp_provisioning_info_t *info)
{
    wifi_tcp_provisioning_info_t defaults = WIFI_TCP_PROVISIONING_INFO_DEFAULT();
    const wifi_tcp_provisioning_info_t *cfg = info ? info : &defaults;
    wifi_tcp_prov_ctx_t *ctx;
    esp_wifi_setting_handle_t setting;
    size_t ssid_len;
    size_t password_len;

    if (!cfg->ap_ssid || !cfg->app_host || cfg->app_port == 0) {
        return NULL;
    }
    ssid_len = strnlen(cfg->ap_ssid, sizeof(ctx->ap_ssid));
    password_len = cfg->ap_password
        ? strnlen(cfg->ap_password, sizeof(ctx->ap_password)) : 0;
    if (ssid_len == 0 || ssid_len >= 32 || password_len >= 64 ||
        strlen(cfg->app_host) >= sizeof(ctx->app_host)) {
        return NULL;
    }

    taskENTER_CRITICAL(&s_prov_lock);
    if (s_prov_ctx != NULL) {
        setting = s_prov_ctx->setting;
        taskEXIT_CRITICAL(&s_prov_lock);
        return setting;
    }
    taskEXIT_CRITICAL(&s_prov_lock);

    setting = esp_wifi_setting_create("vnpt_tcp_provisioning");
    if (!setting) {
        return NULL;
    }
    ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        esp_wifi_setting_destroy(setting);
        return NULL;
    }

    memcpy(ctx->ap_ssid, cfg->ap_ssid, ssid_len);
    if (password_len > 0) {
        memcpy(ctx->ap_password, cfg->ap_password, password_len);
    }
    strcpy(ctx->app_host, cfg->app_host);
    ctx->app_port = cfg->app_port;
    ctx->ap_channel = (cfg->ap_channel > 0 && cfg->ap_channel <= 13)
        ? (uint8_t)cfg->ap_channel : 6;
    ctx->credentials_cb = cfg->credentials_cb;
    ctx->credentials_ctx = cfg->credentials_ctx;
    ctx->setting = setting;
    ctx->socket_fd = -1;

    esp_wifi_setting_set_data(setting, ctx);
    esp_wifi_setting_register_function(setting, prv_prov_start,
                                       prv_prov_stop, prv_prov_teardown);

    taskENTER_CRITICAL(&s_prov_lock);
    s_prov_ctx = ctx;
    taskEXIT_CRITICAL(&s_prov_lock);
    return setting;
}

static const char *prv_service_state_name(wifi_tcp_state_t state)
{
    switch (state) {
        case WIFI_TCP_STATE_IDLE:                  return "IDLE";
        case WIFI_TCP_STATE_PLAY_BOOT_AUDIO:       return "PLAY_BOOT_AUDIO";
        case WIFI_TCP_STATE_WAIT_CREDENTIALS:      return "WAIT_CREDENTIALS";
        case WIFI_TCP_STATE_PLAY_CONNECTING_AUDIO: return "PLAY_CONNECTING_AUDIO";
        case WIFI_TCP_STATE_CONNECTING_STA:        return "CONNECTING_STA";
        case WIFI_TCP_STATE_CONNECTED:             return "CONNECTED";
        case WIFI_TCP_STATE_FAILED:                return "FAILED";
        default:                                   return "UNKNOWN";
    }
}

static void prv_service_set_state(wifi_tcp_service_ctx_t *ctx,
                                  wifi_tcp_state_t state)
{
    wifi_tcp_state_t previous;

    taskENTER_CRITICAL(&s_service_lock);
    previous = ctx->state;
    ctx->state = state;
    if (state == WIFI_TCP_STATE_CONNECTING_STA) {
        ctx->sta_disconnect_retry = 0;
    }
    taskEXIT_CRITICAL(&s_service_lock);

    ESP_LOGI(TAG, "WiFi provisioning state: %s -> %s",
             prv_service_state_name(previous), prv_service_state_name(state));
}

static void prv_service_set_ready(wifi_tcp_service_ctx_t *ctx, bool ready)
{
    taskENTER_CRITICAL(&s_service_lock);
    ctx->ready = ready;
    taskEXIT_CRITICAL(&s_service_lock);
}

static void prv_service_set_provisioning(wifi_tcp_service_ctx_t *ctx,
                                         bool provisioning)
{
    taskENTER_CRITICAL(&s_service_lock);
    ctx->provisioning = provisioning;
    taskEXIT_CRITICAL(&s_service_lock);
}

static esp_err_t prv_service_post_event(wifi_tcp_service_ctx_t *ctx,
                                        wifi_tcp_event_type_t type,
                                        const wifi_config_t *wifi_cfg)
{
    wifi_tcp_event_t event = {
        .type = type,
        .has_wifi_cfg = (wifi_cfg != NULL),
    };

    if (!ctx->event_queue) {
        return ESP_ERR_INVALID_STATE;
    }
    if (wifi_cfg) {
        memcpy(&event.wifi_cfg, wifi_cfg, sizeof(event.wifi_cfg));
    }
    if (xQueueSend(ctx->event_queue, &event, pdMS_TO_TICKS(100)) != pdTRUE) {
        ESP_LOGE(TAG, "WiFi event queue full, event=%d", (int)type);
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

static void prv_service_sta_retry_timer_cb(void *arg)
{
    wifi_tcp_service_ctx_t *ctx = (wifi_tcp_service_ctx_t *)arg;

    prv_service_post_event(ctx, WIFI_TCP_EVENT_STA_RETRY_CONNECT, NULL);
}

static void prv_service_sta_connect_timeout_timer_cb(void *arg)
{
    wifi_tcp_service_ctx_t *ctx = (wifi_tcp_service_ctx_t *)arg;

    prv_service_post_event(ctx, WIFI_TCP_EVENT_STA_CONNECT_TIMEOUT, NULL);
}

/* Goi ngay khi vao trang thai CONNECTING_STA (ca 3 duong: boot reconnect
 * SSID da luu, boot reconnect fallback tu flash, va app gui credentials moi)
 * de bat dau ngan sach 45s (WIFI_TCP_STA_CONNECT_TOTAL_TIMEOUT_MS). */
static void prv_sta_connect_timeout_start(wifi_tcp_service_ctx_t *ctx)
{
    if (!ctx->sta_connect_timeout_timer) {
        return;
    }
    if (esp_timer_is_active(ctx->sta_connect_timeout_timer)) {
        esp_timer_stop(ctx->sta_connect_timeout_timer);
    }
    esp_timer_start_once(
        ctx->sta_connect_timeout_timer,
        (uint64_t)WIFI_TCP_STA_CONNECT_TOTAL_TIMEOUT_MS * 1000);
}

static void prv_sta_connect_timeout_stop(wifi_tcp_service_ctx_t *ctx)
{
    if (ctx->sta_connect_timeout_timer &&
        esp_timer_is_active(ctx->sta_connect_timeout_timer)) {
        esp_timer_stop(ctx->sta_connect_timeout_timer);
    }
}

static void prv_service_boot_reconnect_retry_timer_cb(void *arg)
{
    wifi_tcp_service_ctx_t *ctx = (wifi_tcp_service_ctx_t *)arg;

    prv_service_post_event(ctx, WIFI_TCP_EVENT_BOOT_RECONNECT_RETRY, NULL);
}

/* Goi tu prv_sta_connect_give_up() khi bo cuoc MA dang o boot_reconnect_mode:
 * hen WIFI_TCP_BOOT_RECONNECT_RETRY_MS de tu am tham thu lai, khong can nguoi
 * dung lam gi. */
static void prv_boot_reconnect_retry_start(wifi_tcp_service_ctx_t *ctx)
{
    if (!ctx->boot_reconnect_retry_timer) {
        return;
    }
    if (esp_timer_is_active(ctx->boot_reconnect_retry_timer)) {
        esp_timer_stop(ctx->boot_reconnect_retry_timer);
    }
    esp_timer_start_once(
        ctx->boot_reconnect_retry_timer,
        (uint64_t)WIFI_TCP_BOOT_RECONNECT_RETRY_MS * 1000);
}

/* Huy vong lap am tham retry - goi khi GOT_IP thanh cong lan dau hoac nguoi
 * dung chuyen sang ghep noi thu cong (WIFI_TCP_EVENT_START/CREDENTIALS_RECEIVED),
 * de khong con lan retry am tham nao chen vao giua phien ghep noi moi. */
static void prv_boot_reconnect_retry_stop(wifi_tcp_service_ctx_t *ctx)
{
    if (ctx->boot_reconnect_retry_timer &&
        esp_timer_is_active(ctx->boot_reconnect_retry_timer)) {
        esp_timer_stop(ctx->boot_reconnect_retry_timer);
    }
    ctx->boot_reconnect_mode = false;
    ctx->boot_reconnect_fail_announced = false;
}

static esp_err_t prv_service_credentials_received_cb(
    const wifi_config_t *wifi_cfg,
    void *user_ctx)
{
    wifi_tcp_service_ctx_t *ctx = (wifi_tcp_service_ctx_t *)user_ctx;

    if (!ctx || !wifi_cfg) {
        return ESP_ERR_INVALID_ARG;
    }

    ESP_LOGI(TAG, "Queue credentials event for SSID=%s",
             (char *)wifi_cfg->sta.ssid);
    return prv_service_post_event(ctx, WIFI_TCP_EVENT_CREDENTIALS_RECEIVED,
                                  wifi_cfg);
}

static void prv_notify_app_wifi_evt(app_wifi_evt_t evt)
{
    app_msg_t m = { .src = MSG_SRC_WIFI };
    m.u.wifi.evt = evt;
    if (!app_process_send(&m)) {
        ESP_LOGW(TAG, "app_process queue full, dropping wifi evt=%d", (int)evt);
    }
}


static void prv_sta_connect_give_up(wifi_tcp_service_ctx_t *ctx,
                                    const char *reason)
{
    bool announce = !ctx->boot_reconnect_mode || !ctx->boot_reconnect_fail_announced;

    if (announce) {
        ESP_LOGE(TAG, "Giving up STA connect attempt: %s", reason);
    } else {
        ESP_LOGW(TAG, "Silent boot-reconnect retry failed: %s", reason);
    }
    if (ctx->sta_retry_timer) {
        esp_timer_stop(ctx->sta_retry_timer);
    }
    prv_sta_connect_timeout_stop(ctx);
    // Huy task ping internet-check con dang chay nen (neu co), tranh no
    // song sot qua phien pair moi roi bat ngo bao NO6 lan 2 (epoch mismatch).
    s_net_check_epoch++;
    // Dung han setting_timer 180s cua wifi_service (ADF): neu khong stop o day,
    // no van dem ngam trong nen tu lan pair truoc, khien lan nhan giu vao lai
    // pairing mode ke tiep chi con lai thoi gian du chu khong phai 180s moi.
    if (ctx->service && ctx->provisioning_setting &&
        ctx->provisioning_index >= 1) {
        wifi_service_setting_stop(ctx->service, ctx->provisioning_index);
    }
    wifi_service_disconnect(ctx->service);
    prv_service_set_provisioning(ctx, false);
    prv_service_set_state(ctx, WIFI_TCP_STATE_FAILED);

    if (announce) {
        PlayMP3File(NO6);
        prv_notify_app_wifi_evt(WIFI_EVT_CONNECTFAIL_TIMEOUT);
        ctx->boot_reconnect_fail_announced = true;
    }

    if (ctx->boot_reconnect_mode) {
        prv_boot_reconnect_retry_start(ctx);
    }
}

/* Huy moi lan kiem tra internet dang cho ket qua (goi khi STA disconnect -
 * dien ap/mang da doi, ket qua ping dang cho khong con y nghia gi nua). */
static void wifi_tcp_cancel_internet_check(void)
{
    s_net_check_epoch++;
}

typedef struct {
    SemaphoreHandle_t done;
    volatile int success_count;
} wifi_tcp_ping_ctx_t;

static void wifi_tcp_ping_on_success(esp_ping_handle_t hdl, void *args)
{
    (void)hdl;
    wifi_tcp_ping_ctx_t *ctx = (wifi_tcp_ping_ctx_t *)args;
    if (ctx) {
        ctx->success_count++;
    }
}

static void wifi_tcp_ping_on_end(esp_ping_handle_t hdl, void *args)
{
    (void)hdl;
    wifi_tcp_ping_ctx_t *ctx = (wifi_tcp_ping_ctx_t *)args;
    if (ctx && ctx->done) {
        xSemaphoreGive(ctx->done);
    }
}

static bool wifi_tcp_ping_round(void)
{
    ip_addr_t target = {0};
    if (!ipaddr_aton(WIFI_TCP_PING_TARGET_IP, &target)) {
        ESP_LOGE(TAG, "Internet check: bad target IP %s", WIFI_TCP_PING_TARGET_IP);
        return false;
    }

    wifi_tcp_ping_ctx_t ctx = {
        .done = xSemaphoreCreateBinary(),
        .success_count = 0,
    };
    if (!ctx.done) {
        return false;
    }

    esp_ping_config_t config = ESP_PING_DEFAULT_CONFIG();
    config.target_addr = target;
    config.count = WIFI_TCP_PING_SUCCESS_COUNT;
    config.interval_ms = WIFI_TCP_PING_INTERVAL_MS;
    config.timeout_ms = WIFI_TCP_PING_TIMEOUT_MS;

    esp_ping_callbacks_t cbs = {
        .cb_args = &ctx,
        .on_ping_success = wifi_tcp_ping_on_success,
        .on_ping_timeout = NULL,
        .on_ping_end = wifi_tcp_ping_on_end,
    };

    bool ok = false;
    esp_ping_handle_t handle = NULL;
    if (esp_ping_new_session(&config, &cbs, &handle) == ESP_OK) {
        esp_ping_start(handle);
        if (xSemaphoreTake(ctx.done, pdMS_TO_TICKS(WIFI_TCP_PING_ROUND_TIMEOUT_MS)) != pdTRUE) {
            ESP_LOGE(TAG, "Internet check: ping round exceeded %dms margin, waiting a bit more before cleanup",
                     WIFI_TCP_PING_ROUND_TIMEOUT_MS);
            esp_ping_stop(handle);
            xSemaphoreTake(ctx.done, pdMS_TO_TICKS(WIFI_TCP_PING_TIMEOUT_MS + 500));
        }
        esp_ping_stop(handle);
        esp_ping_delete_session(handle);
        ok = (ctx.success_count >= WIFI_TCP_PING_SUCCESS_COUNT);
    } else {
        ESP_LOGW(TAG, "Internet check: esp_ping_new_session failed");
    }
    vSemaphoreDelete(ctx.done);
    return ok;
}

/* Task rieng: lap lai wifi_tcp_ping_round() cho toi khi thanh cong hoac het
 * WIFI_TCP_INTERNET_CHECK_TOTAL_MS. Tu huy sau khi bao ket qua (hoac lang le
 * thoat neu epoch da bi vuot mat boi mot lan GOT_IP/disconnect khac). */
static void wifi_tcp_net_check_task(void *arg)
{
    uint32_t my_epoch = (uint32_t)(uintptr_t)arg;
    TickType_t start_tick = xTaskGetTickCount();
    bool ok = false;

    ESP_LOGI(TAG, "Internet check: pinging %s (need %d replies, timeout %ds)",
             WIFI_TCP_PING_TARGET_IP, WIFI_TCP_PING_SUCCESS_COUNT,
             WIFI_TCP_INTERNET_CHECK_TOTAL_MS / 1000);

    while ((xTaskGetTickCount() - start_tick) < pdMS_TO_TICKS(WIFI_TCP_INTERNET_CHECK_TOTAL_MS)) {
        if (s_net_check_epoch != my_epoch) {
            ESP_LOGI(TAG, "Internet check: superseded by a newer connect/disconnect, abort");
            vTaskDelete(NULL);
            return;
        }
        if (wifi_tcp_ping_round()) {
            ok = true;
            break;
        }
    }

    if (s_net_check_epoch == my_epoch) {
        if (ok) {
            ESP_LOGI(TAG, "Internet check: ping OK, reporting connected");
            prv_service_post_event(&s_service_ctx, WIFI_TCP_EVENT_INTERNET_OK, NULL);
        } else {
            ESP_LOGW(TAG, "Internet check: no reply from %s within %ds, treating as connect failure",
                     WIFI_TCP_PING_TARGET_IP, WIFI_TCP_INTERNET_CHECK_TOTAL_MS / 1000);
            prv_service_post_event(&s_service_ctx, WIFI_TCP_EVENT_INTERNET_FAILED, NULL);
        }
    } else {
        ESP_LOGI(TAG, "Internet check: superseded, result discarded");
    }
    vTaskDelete(NULL);
}

/* Goi thay cho prv_notify_app_wifi_evt(WIFI_EVT_CONNECTED) truc tiep tai moi
 * diem GOT_IP: chi bao "ket noi mang thanh cong" cho app_process sau khi xac
 * nhan duoc internet that (xem giai thich o dau file, khu vuc
 * WIFI_TCP_PING_TARGET_IP). */
static void wifi_tcp_start_internet_check(void)
{
    uint32_t my_epoch = ++s_net_check_epoch;
    if (xTaskCreate(wifi_tcp_net_check_task, "wifi_net_chk",
                    WIFI_TCP_NET_CHECK_TASK_STACK, (void *)(uintptr_t)my_epoch,
                    WIFI_TCP_NET_CHECK_TASK_PRIO, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Cannot create internet-check task, reporting connected without ping check");
        prv_service_post_event(&s_service_ctx, WIFI_TCP_EVENT_INTERNET_OK, NULL);
    }
}

static void prv_service_log_connected(const wifi_config_t *wifi_cfg)
{
    esp_netif_t *sta_netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip_info = {0};
    const char *ssid = wifi_cfg ? (char *)wifi_cfg->sta.ssid : "";

    if (sta_netif && esp_netif_get_ip_info(sta_netif, &ip_info) == ESP_OK) {
        ESP_LOGI(TAG, "APP TCP WiFi connected: SSID=%s, IP=" IPSTR,
                 ssid, IP2STR(&ip_info.ip));
    } else {
        ESP_LOGI(TAG, "APP TCP WiFi connected: SSID=%s", ssid);
    }
}

static void prv_service_controller_task(void *arg)
{
    wifi_tcp_service_ctx_t *ctx = (wifi_tcp_service_ctx_t *)arg;
    wifi_tcp_event_t event;
    wifi_config_t active_cfg = {0};

    while (true) {
        if (xQueueReceive(ctx->event_queue, &event, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        switch (event.type) {
            case WIFI_TCP_EVENT_START: {
                wifi_tcp_state_t state;

                taskENTER_CRITICAL(&s_service_lock);
                state = ctx->state;
                taskEXIT_CRITICAL(&s_service_lock);
                if (state != WIFI_TCP_STATE_IDLE &&
                    state != WIFI_TCP_STATE_FAILED &&
                    state != WIFI_TCP_STATE_CONNECTED) {
                    ESP_LOGW(TAG, "Ignore START event in state %s",
                             prv_service_state_name(state));
                    break;
                }

                /* Nguoi dung chu dong chuyen sang ghep noi qua app (vd VOLUP
                 * long press): huy moi vong am tham boot-reconnect con dang
                 * cho o WIFI_TCP_STATE_FAILED, khong de no chen wifi_service_connect()
                 * vao giua phien AP+pairing sap bat dau. */
                prv_boot_reconnect_retry_stop(ctx);

                memset(&active_cfg, 0, sizeof(active_cfg));
                prv_service_set_state(ctx, WIFI_TCP_STATE_PLAY_BOOT_AUDIO);


                if (!ctx->service || !ctx->provisioning_setting ||
                    ctx->provisioning_index < 1) {
                    ESP_LOGE(TAG, "TCP provisioning service is not ready");
                    prv_service_set_state(ctx, WIFI_TCP_STATE_FAILED);
                    break;
                }

                esp_err_t err = wifi_service_setting_start(
                    ctx->service, ctx->provisioning_index);
                if (err != ESP_OK) {
                    ESP_LOGE(TAG, "Cannot start TCP provisioning: %s",
                             esp_err_to_name(err));
                    prv_service_set_state(ctx, WIFI_TCP_STATE_FAILED);
                    break;
                }

                prv_service_set_provisioning(ctx, true);
                prv_service_set_state(ctx, WIFI_TCP_STATE_WAIT_CREDENTIALS);
                ESP_LOGI(TAG,
                         "NO33 and NO48 completed; SoftAP + TCP start requested");
                break;
            }

            case WIFI_TCP_EVENT_STOP:
                if (ctx->sta_retry_timer) {
                    esp_timer_stop(ctx->sta_retry_timer);
                }
                prv_sta_connect_timeout_stop(ctx);
                prv_boot_reconnect_retry_stop(ctx);
                if (ctx->service && ctx->provisioning_setting &&
                    ctx->provisioning_index >= 1) {
                    wifi_service_setting_stop(ctx->service,
                                              ctx->provisioning_index);
                }
                prv_service_set_provisioning(ctx, false);
                memset(&active_cfg, 0, sizeof(active_cfg));
                prv_service_set_state(ctx, WIFI_TCP_STATE_IDLE);
                ESP_LOGI(TAG, "TCP WiFi provisioning stopped");
                break;

            case WIFI_TCP_EVENT_CREDENTIALS_RECEIVED: {
                wifi_tcp_state_t state;

                taskENTER_CRITICAL(&s_service_lock);
                state = ctx->state;
                taskEXIT_CRITICAL(&s_service_lock);
                if (state != WIFI_TCP_STATE_WAIT_CREDENTIALS ||
                    !event.has_wifi_cfg) {
                    ESP_LOGW(TAG, "Ignore credentials event in state %s",
                             prv_service_state_name(state));
                    break;
                }

                memcpy(&active_cfg, &event.wifi_cfg, sizeof(active_cfg));
                prv_service_set_state(ctx,WIFI_TCP_STATE_PLAY_CONNECTING_AUDIO);
                PlayMP3File(NO4);
                prv_service_set_state(ctx, WIFI_TCP_STATE_CONNECTING_STA);
                prv_sta_connect_timeout_start(ctx);

                esp_err_t err = wifi_tcp_provisioning_apply_credentials(ctx->provisioning_setting, &active_cfg);
                if (err != ESP_OK) {
                    ESP_LOGE(TAG, "Cannot apply received WiFi credentials: %s",esp_err_to_name(err));
                    prv_sta_connect_timeout_stop(ctx);
                    prv_service_set_provisioning(ctx, false);
                    prv_service_set_state(ctx, WIFI_TCP_STATE_FAILED);
                    PlayMP3File(NO6);
                    prv_notify_app_wifi_evt(WIFI_EVT_CONNECTFAIL_TIMEOUT);
                }
                break;
            }

            case WIFI_TCP_EVENT_STA_GOT_IP: {
                wifi_tcp_state_t state;

                taskENTER_CRITICAL(&s_service_lock);
                state = ctx->state;
                taskEXIT_CRITICAL(&s_service_lock);
                if (state != WIFI_TCP_STATE_CONNECTING_STA) {
                    ESP_LOGI(TAG, "STA connected outside provisioning flow");
                    wifi_tcp_start_internet_check();
                    break;
                }
                /* Moi co IP thoi, chua biet co internet that hay khong: giu
                 * nguyen CONNECTING_STA + ngan sach 45s de neu bi AP da ra ngay
                 * thi duong give_up (NO6) van chay duoc. Chot trang thai, tat
                 * timer va luu SSID/PASS o WIFI_TCP_EVENT_INTERNET_OK. */
                if (event.has_wifi_cfg) {
                    memcpy(&active_cfg, &event.wifi_cfg, sizeof(active_cfg));
                }
                prv_service_set_provisioning(ctx, false);
                prv_service_log_connected(&active_cfg);

                /* KHONG phat NO5 o day: app_process moi la noi duy nhat quyet
                 * dinh co bao "ket noi mang thanh cong" hay khong (co
                 * s_announce_reconnect - SRS FW12: mat mang < 45s thi lan ket
                 * noi lai phai hoan toan im lang). Phat them o day vua lam NO5
                 * keu 2 lan cho cung mot lan got-IP, vua pha vo luat im lang do. */
                wifi_tcp_start_internet_check();
                break;
            }

            case WIFI_TCP_EVENT_STA_DISCONNECTED: {
                wifi_tcp_state_t state;
                uint8_t retry_count = 0;

                taskENTER_CRITICAL(&s_service_lock);
                state = ctx->state;
                if (state == WIFI_TCP_STATE_CONNECTING_STA) {
                    retry_count = ++ctx->sta_disconnect_retry;
                }
                taskEXIT_CRITICAL(&s_service_lock);

                if (state == WIFI_TCP_STATE_CONNECTING_STA) {
                    ESP_LOGW(TAG,
                             "STA disconnected while connecting SSID=%s; waiting for retry/timeout (%u/%u)",
                             (char *)active_cfg.sta.ssid, retry_count,
                             WIFI_TCP_STA_DISCONNECT_MAX_RETRY);
                    if (retry_count >= WIFI_TCP_STA_DISCONNECT_MAX_RETRY) {
                        prv_sta_connect_give_up(ctx,
                            "too many STA disconnects while connecting "
                            "(runaway reconnect loop safety net)");
                    } else if (ctx->sta_retry_timer) {
                        /* wifi_service does not retry esp_wifi_connect() on
                         * its own inside an active provisioning "setting" --
                         * force our own retry after a short grace period so
                         * this doesn't sit idle until the 180s setting
                         * timeout (see WIFI_TCP_STA_RETRY_DELAY_MS above). */
                        esp_timer_stop(ctx->sta_retry_timer);
                        esp_timer_start_once(
                            ctx->sta_retry_timer,
                            (uint64_t)WIFI_TCP_STA_RETRY_DELAY_MS * 1000);
                    }
                }
                break;
            }

            case WIFI_TCP_EVENT_STA_RETRY_CONNECT: {
                wifi_tcp_state_t state;

                taskENTER_CRITICAL(&s_service_lock);
                state = ctx->state;
                taskEXIT_CRITICAL(&s_service_lock);
                if (state == WIFI_TCP_STATE_CONNECTING_STA) {
                    ESP_LOGW(TAG,
                             "No further Wi-Fi state change after disconnect; forcing reconnect to SSID=%s",
                             (char *)active_cfg.sta.ssid);
                    esp_wifi_connect();
                }
                break;
            }

            case WIFI_TCP_EVENT_STA_CONNECT_TIMEOUT: {
                wifi_tcp_state_t state;

                taskENTER_CRITICAL(&s_service_lock);
                state = ctx->state;
                taskEXIT_CRITICAL(&s_service_lock);
                if (state == WIFI_TCP_STATE_CONNECTING_STA) {
                    prv_sta_connect_give_up(ctx,
                        "STA connect budget (45s) exceeded");
                }
                break;
            }

            case WIFI_TCP_EVENT_BOOT_RECONNECT_RETRY: {
                wifi_tcp_state_t state;

                taskENTER_CRITICAL(&s_service_lock);
                state = ctx->state;
                taskEXIT_CRITICAL(&s_service_lock);
                if (state != WIFI_TCP_STATE_FAILED || !ctx->boot_reconnect_mode) {
                    // Da ket noi lai, hoac nguoi dung da chuyen sang ghep noi
                    // thu cong (prv_boot_reconnect_retry_stop() da huy timer) -
                    // su kien nay khong con y nghia gi nua.
                    break;
                }
                ESP_LOGI(TAG, "Boot reconnect: silent retry to saved WiFi ssid=%s",
                         g_data_login.ssid);
                prv_service_set_state(ctx, WIFI_TCP_STATE_CONNECTING_STA);
                prv_sta_connect_timeout_start(ctx);
                esp_err_t err = wifi_service_connect(ctx->service);
                if (err != ESP_OK) {
                    prv_sta_connect_give_up(ctx,
                        "silent boot-reconnect retry: connect() call failed");
                }
                break;
            }

            case WIFI_TCP_EVENT_INTERNET_OK: {
                wifi_tcp_state_t state;

                taskENTER_CRITICAL(&s_service_lock);
                state = ctx->state;
                taskEXIT_CRITICAL(&s_service_lock);
                // Guard nhu INTERNET_FAILED: bo qua neu la ket qua tre cua
                // phien connect truoc, da chuyen sang trang thai khac roi.
                if (state != WIFI_TCP_STATE_CONNECTING_STA) {
                    break;
                }
                /* Gio moi thuc su la ket noi thanh cong -> chot state, dung moi
                 * vong retry va luu SSID/PASS (pair that bai thi khong ghi flash) */
                if (ctx->sta_retry_timer) {
                    esp_timer_stop(ctx->sta_retry_timer);
                }
                prv_sta_connect_timeout_stop(ctx);
                prv_boot_reconnect_retry_stop(ctx);
                prv_service_set_state(ctx, WIFI_TCP_STATE_CONNECTED);
                if (active_cfg.sta.ssid[0] != '\0') {
                    wifi_ctrl_config_json_save((char *)active_cfg.sta.ssid,
                                               (char *)active_cfg.sta.password);
                }
                prv_notify_app_wifi_evt(WIFI_EVT_CONNECTED);
                break;
            }

            case WIFI_TCP_EVENT_INTERNET_FAILED: {
                wifi_tcp_state_t state;

                taskENTER_CRITICAL(&s_service_lock);
                state = ctx->state;
                taskEXIT_CRITICAL(&s_service_lock);
                // Guard nhu moi case khac: event nay co the la tin nhan cu cua
                // phien connect truoc, ban ra sau khi da sang pair moi.
                if (state == WIFI_TCP_STATE_CONNECTING_STA) {
                    prv_sta_connect_give_up(ctx, "no internet (ping 8.8.8.8 failed)");
                }
                break;
            }

            case WIFI_TCP_EVENT_ABORT:
                /* Da tuyen bo ghep noi that bai (NO8): tat han radio STA va moi
                 * vong retry, khong de no am tham ket noi lai roi pair xong sau
                 * khi nguoi dung da nghe "that bai". */
                if (ctx->sta_retry_timer) {
                    esp_timer_stop(ctx->sta_retry_timer);
                }
                prv_sta_connect_timeout_stop(ctx);
                prv_boot_reconnect_retry_stop(ctx);
                wifi_tcp_cancel_internet_check();
                if (ctx->service && ctx->provisioning_setting &&
                    ctx->provisioning_index >= 1) {
                    wifi_service_setting_stop(ctx->service,
                                              ctx->provisioning_index);
                }
                prv_service_set_provisioning(ctx, false);
                /* Dat FAILED TRUOC khi disconnect: STA_DISCONNECTED/RETRY_CONNECT
                 * chi hanh dong khi state == CONNECTING_STA nen se thanh no-op. */
                prv_service_set_state(ctx, WIFI_TCP_STATE_FAILED);
                wifi_service_disconnect(ctx->service);
                memset(&active_cfg, 0, sizeof(active_cfg));
                ESP_LOGW(TAG, "Wi-Fi aborted: ngat STA, cho nguoi dung bam (+) pair lai");
                break;

            case WIFI_TCP_EVENT_TIMEOUT: {
                wifi_tcp_state_t state;

                taskENTER_CRITICAL(&s_service_lock);
                state = ctx->state;
                taskEXIT_CRITICAL(&s_service_lock);
                if (state == WIFI_TCP_STATE_WAIT_CREDENTIALS ||
                    state == WIFI_TCP_STATE_CONNECTING_STA) {
                    if (ctx->sta_retry_timer) {
                        esp_timer_stop(ctx->sta_retry_timer);
                    }
                    prv_sta_connect_timeout_stop(ctx);
                    wifi_service_disconnect(ctx->service);
                    prv_service_set_provisioning(ctx, false);
                    prv_service_set_state(ctx, WIFI_TCP_STATE_FAILED);
                    ESP_LOGE(TAG, "TCP WiFi provisioning timed out");
                    // Phat NO6 vo dieu kien: truoc day chi phat khi state la
                    // WAIT_CREDENTIALS, voi gia dinh neu da toi CONNECTING_STA
                    // thi duong give-up 45s (prv_sta_connect_give_up) luon tu
                    // bao NO6 truoc khi timer 180s nay kip het han. Gia dinh do
                    // sai khi buoc WAIT_CREDENTIALS (vd cho dien thoai ket noi)
                    // da choan gan het 180s, khien timer ngoai nay bat CONNECTING_STA
                    // truoc khi 45s-budget rieng kip chay xong -> im lang, khong
                    // ai bao NO6. Du la nhanh nao thi phien pair cung da that
                    // bai that su, nguoi dung deu can duoc bao.
                    PlayMP3File(NO6);
                    prv_notify_app_wifi_evt(WIFI_EVT_CONNECTFAIL_TIMEOUT);
                }
                break;
            }

            case WIFI_TCP_EVENT_FAILED: {
                wifi_tcp_state_t state;

                taskENTER_CRITICAL(&s_service_lock);
                state = ctx->state;
                taskEXIT_CRITICAL(&s_service_lock);
                if (state == WIFI_TCP_STATE_WAIT_CREDENTIALS ||
                    state == WIFI_TCP_STATE_CONNECTING_STA) {
                    prv_service_set_provisioning(ctx, false);
                    prv_service_set_state(ctx, WIFI_TCP_STATE_FAILED);
                    ESP_LOGE(TAG, "TCP WiFi provisioning failed");
                    PlayMP3File(NO6);
                    prv_notify_app_wifi_evt(WIFI_EVT_CONNECTFAIL_TIMEOUT);
                }
                break;
            }

            default:
                break;
        }
    }
}

static esp_err_t prv_service_controller_init(wifi_tcp_service_ctx_t *ctx)
{
    if (ctx->event_queue && ctx->controller_task) {
        return ESP_OK;
    }

    ctx->event_queue = xQueueCreate(WIFI_TCP_CTRL_QUEUE_LEN,
                                    sizeof(wifi_tcp_event_t));
    if (!ctx->event_queue) {
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(prv_service_controller_task, "wifi_tcp_ctrl",
                    WIFI_TCP_CTRL_TASK_STACK, ctx,
                    WIFI_TCP_CTRL_TASK_PRIO,
                    &ctx->controller_task) != pdPASS) {
        vQueueDelete(ctx->event_queue);
        ctx->event_queue = NULL;
        return ESP_ERR_NO_MEM;
    }

    if (!ctx->sta_retry_timer) {
        const esp_timer_create_args_t timer_args = {
            .callback = prv_service_sta_retry_timer_cb,
            .arg = ctx,
            .name = "wifi_tcp_sta_retry",
        };
        esp_err_t err = esp_timer_create(&timer_args, &ctx->sta_retry_timer);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Cannot create STA retry timer: %s",
                     esp_err_to_name(err));
            vTaskDelete(ctx->controller_task);
            ctx->controller_task = NULL;
            vQueueDelete(ctx->event_queue);
            ctx->event_queue = NULL;
            return err;
        }
    }
    if (!ctx->sta_connect_timeout_timer) {
        const esp_timer_create_args_t timer_args = {
            .callback = prv_service_sta_connect_timeout_timer_cb,
            .arg = ctx,
            .name = "wifi_tcp_sta_cn_to",
        };
        esp_err_t err = esp_timer_create(&timer_args,
                                         &ctx->sta_connect_timeout_timer);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Cannot create STA connect timeout timer: %s",
                     esp_err_to_name(err));
            esp_timer_delete(ctx->sta_retry_timer);
            ctx->sta_retry_timer = NULL;
            vTaskDelete(ctx->controller_task);
            ctx->controller_task = NULL;
            vQueueDelete(ctx->event_queue);
            ctx->event_queue = NULL;
            return err;
        }
    }
    if (!ctx->boot_reconnect_retry_timer) {
        const esp_timer_create_args_t timer_args = {
            .callback = prv_service_boot_reconnect_retry_timer_cb,
            .arg = ctx,
            .name = "wifi_tcp_bt_rc_rty",
        };
        esp_err_t err = esp_timer_create(&timer_args,
                                         &ctx->boot_reconnect_retry_timer);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Cannot create boot-reconnect retry timer: %s",
                     esp_err_to_name(err));
            esp_timer_delete(ctx->sta_connect_timeout_timer);
            ctx->sta_connect_timeout_timer = NULL;
            esp_timer_delete(ctx->sta_retry_timer);
            ctx->sta_retry_timer = NULL;
            vTaskDelete(ctx->controller_task);
            ctx->controller_task = NULL;
            vQueueDelete(ctx->event_queue);
            ctx->event_queue = NULL;
            return err;
        }
    }
    return ESP_OK;
}

static esp_err_t prv_service_event_cb(periph_service_handle_t handle,
                                      periph_service_event_t *event,
                                      void *user_ctx)
{
    wifi_tcp_service_ctx_t *ctx = (wifi_tcp_service_ctx_t *)user_ctx;

    if (!ctx || !event || PoweroffwaitFlag()) {
        return ESP_OK;
    }

    switch (event->type) {
        case WIFI_SERV_EVENT_CONNECTED: {
            wifi_config_t connected_cfg = {0};

            xEventGroupSetBits(ctx->connection_events,
                               WIFI_TCP_CONNECTED_BIT);
            if (wifi_service_get_last_ssid_cfg(handle, &connected_cfg) == ESP_OK) {
                prv_service_post_event(ctx, WIFI_TCP_EVENT_STA_GOT_IP,
                                       &connected_cfg);
            } else {
                prv_service_post_event(ctx, WIFI_TCP_EVENT_STA_GOT_IP, NULL);
            }
            break;
        }

        case WIFI_SERV_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "wifi_service: DISCONNECTED");
            xEventGroupClearBits(ctx->connection_events,
                                 WIFI_TCP_CONNECTED_BIT);
            wifi_tcp_cancel_internet_check();
            prv_service_post_event(ctx, WIFI_TCP_EVENT_STA_DISCONNECTED, NULL);
            prv_notify_app_wifi_evt(WIFI_EVT_DISCONNECTED);
            break;

        case WIFI_SERV_EVENT_SETTING_TIMEOUT:
            ESP_LOGW(TAG, "wifi_service: provisioning timed out");
            prv_service_post_event(ctx, WIFI_TCP_EVENT_TIMEOUT, NULL);
            break;

        case WIFI_SERV_EVENT_SETTING_FAILED:
            ESP_LOGW(TAG, "wifi_service: provisioning failed");
            prv_service_post_event(ctx, WIFI_TCP_EVENT_FAILED, NULL);
            break;

        case WIFI_SERV_EVENT_SETTING_FINISHED:
            ESP_LOGI(TAG,
                     "wifi_service: credentials accepted; waiting for STA IP");
            break;

        default:
            break;
    }
    return ESP_OK;
}

static esp_err_t prv_service_register_provisioning(
    wifi_tcp_service_ctx_t *ctx)
{
    wifi_tcp_provisioning_info_t info = WIFI_TCP_PROVISIONING_INFO_DEFAULT();
    uint8_t mac[6] = {0};
    char suffix[5] = {0};
    char ap_ssid[33];
    size_t sn_len = strnlen(ctx->device_sn, sizeof(ctx->device_sn));
    int registered_index = 0;
    esp_err_t err;

    if (sn_len > 0) {
        size_t suffix_len = (sn_len > 4) ? 4 : sn_len;
        memcpy(suffix, ctx->device_sn + sn_len - suffix_len, suffix_len);
        suffix[suffix_len] = '\0';
    } else {
        esp_read_mac(mac, ESP_MAC_WIFI_STA);
        snprintf(suffix, sizeof(suffix), "%02X%02X", mac[4], mac[5]);
        ESP_LOGW(TAG, "Device SN is empty; using MAC suffix %s for SoftAP",
                 suffix);
    }

    snprintf(ap_ssid, sizeof(ap_ssid), "Tingpay_%s", suffix);
    ESP_LOGI(TAG, "SoftAP SSID: %s", ap_ssid);
    info.ap_ssid = ap_ssid;
    info.credentials_cb = prv_service_credentials_received_cb;
    info.credentials_ctx = ctx;

    ctx->provisioning_setting = wifi_tcp_provisioning_create(&info);
    if (!ctx->provisioning_setting) {
        return ESP_FAIL;
    }

    esp_wifi_setting_register_notify_handle(ctx->provisioning_setting,
                                            (void *)ctx->service);
    err = wifi_service_register_setting_handle(ctx->service,
                                               ctx->provisioning_setting,
                                               &registered_index);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Cannot register TCP provisioning setting: %s",
                 esp_err_to_name(err));
        return err;
    }
    ctx->provisioning_index = registered_index + 1;
    return ESP_OK;
}

/* resetFactory==1 boot path: reconnect using the SSID/PASS already saved in
 * data_login instead of waiting for the phone app.
 *
 * This does NOT reuse wifi_tcp_provisioning_apply_credentials(): that path
 * calls esp_wifi_set_mode() directly from this task, which races against
 * wifi_service's own task that runs esp_wifi_init()/esp_wifi_start()
 * asynchronously right after wifi_service_create() returns -- on a fresh
 * boot that init frequently hasn't run yet, so the direct call fails with
 * ESP_ERR_WIFI_NOT_INIT and the reconnect silently aborts. Going through
 * wifi_service_set_sta_info()+wifi_service_connect() instead posts the
 * request onto wifi_service's own command queue, which that task only
 * drains after its init has completed, so it's ordered correctly no matter
 * how the two tasks get scheduled. */
static void prv_service_connect_saved_wifi(wifi_tcp_service_ctx_t *ctx)
{
    get_data_login();
    if (g_data_login.ssid[0] == '\0') {
        ESP_LOGW(TAG, "Boot: resetFactory set but no saved SSID found");
        return;
    }

    wifi_config_t saved_cfg = {0};
    size_t ssid_len = strnlen(g_data_login.ssid, sizeof(g_data_login.ssid));
    if (ssid_len >= sizeof(saved_cfg.sta.ssid)) {
        ssid_len = sizeof(saved_cfg.sta.ssid) - 1;
    }
    memcpy(saved_cfg.sta.ssid, g_data_login.ssid, ssid_len);

    size_t pass_len = strnlen(g_data_login.password, sizeof(g_data_login.password));
    if (pass_len >= sizeof(saved_cfg.sta.password)) {
        pass_len = sizeof(saved_cfg.sta.password) - 1;
    }
    memcpy(saved_cfg.sta.password, g_data_login.password, pass_len);
    saved_cfg.sta.threshold.authmode = g_data_login.password[0]
        ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;

    ESP_LOGI(TAG, "Boot: reconnecting saved WiFi ssid=%s", g_data_login.ssid);

    ctx->boot_reconnect_mode = true;
    ctx->boot_reconnect_fail_announced = false;
    prv_service_set_state(ctx, WIFI_TCP_STATE_CONNECTING_STA);
    PlayMP3File(NO4);
    prv_sta_connect_timeout_start(ctx);
    esp_err_t err = wifi_service_set_sta_info(ctx->service, &saved_cfg);
    if (err == ESP_OK) {
        err = wifi_service_connect(ctx->service);
    }
    if (err != ESP_OK) {
        char reason[96];
        snprintf(reason, sizeof(reason), "set_sta_info/connect() failed: %s",
                 esp_err_to_name(err));
        prv_sta_connect_give_up(ctx, reason);
    }
}

static void prv_service_connect_flash_wifi(wifi_tcp_service_ctx_t *ctx)
{
    ESP_LOGW(TAG, "Boot: resetFactory set but data_login SSID missing; "
                  "falling back to WiFi credentials stored in flash (NVS)");

    ctx->boot_reconnect_mode = true;
    ctx->boot_reconnect_fail_announced = false;
    prv_service_set_state(ctx, WIFI_TCP_STATE_CONNECTING_STA);
    PlayMP3File(NO4);
    prv_sta_connect_timeout_start(ctx);
    esp_err_t err = wifi_service_connect(ctx->service);
    if (err != ESP_OK) {
        char reason[96];
        snprintf(reason, sizeof(reason), "flash-stored connect() failed: %s",
                 esp_err_to_name(err));
        prv_sta_connect_give_up(ctx, reason);
    }
}

static void prv_service_task(void *arg)
{
    wifi_tcp_service_ctx_t *ctx = (wifi_tcp_service_ctx_t *)arg;
    wifi_service_config_t config = WIFI_SERVICE_DEFAULT_CONFIG();
    esp_err_t err;

    config.evt_cb = prv_service_event_cb;
    config.cb_ctx = ctx;
    config.setting_timeout_s = WIFI_TCP_SERVICE_TIMEOUT_SEC;
    config.task_stack = 4096;

    err = prv_service_controller_init(ctx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Cannot initialize WiFi controller: %s",
                 esp_err_to_name(err));
        goto exit;
    }

    ctx->service = wifi_service_create(&config);
    if (!ctx->service) {
        ESP_LOGE(TAG, "wifi_service_create failed");
        goto exit;
    }

    TaskHandle_t wifi_task = xTaskGetHandle("wifi_serv");
    if (wifi_task) {
        UBaseType_t watermark = uxTaskGetStackHighWaterMark(wifi_task);
        ESP_LOGI(TAG, "wifi_serv initial stack high watermark: %u bytes",
                 (unsigned)(watermark * sizeof(StackType_t)));
    }

    err = prv_service_register_provisioning(ctx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Cannot initialize TCP provisioning: %s",
                 esp_err_to_name(err));
        goto exit;
    }

    prv_service_set_ready(ctx, true);

    // LED: stays red-blinking (NO_NET) until WIFI_EVT_CONNECTED posts NET_UP
    if (is_reset_factory_flag_set() && g_data_login.ssid[0] != '\0') {
        prv_service_connect_saved_wifi(ctx);
    }
    else if (is_reset_factory_flag_set()) {
        // Da tung ghep noi (resetFactory==1) nhung data_login bat ngo mat SSID -
        // xem giai thich day du o khai bao prv_service_connect_flash_wifi().
        prv_service_connect_flash_wifi(ctx);
    }
    else {
#if WIFI_TCP_BOOT_PROVISIONING
        err = wifi_tcp_start_provisioning();
        if (err == ESP_OK) {
            ESP_LOGW(TAG,
                     "TEST MODE: queued NO33 -> NO48 -> TCP provisioning (index=%d)",
                     ctx->provisioning_index);
        } else {
            ESP_LOGE(TAG, "Cannot queue boot TCP provisioning: %s",
                     esp_err_to_name(err));
        }
#else
        ESP_LOGI(TAG, "Boot: no activation/saved WiFi, waiting for provisioning trigger");
#endif
    }

exit:
    taskENTER_CRITICAL(&s_service_lock);
    ctx->service_task = NULL;
    taskEXIT_CRITICAL(&s_service_lock);
    vTaskDelete(NULL);
}

esp_err_t wifi_tcp_start_task(const char *device_sn)
{
    wifi_tcp_service_ctx_t *ctx = &s_service_ctx;
    size_t sn_len = device_sn ? strnlen(device_sn,WIFI_TCP_DEVICE_SN_MAX_LEN + 1) : 0;

    if (sn_len > WIFI_TCP_DEVICE_SN_MAX_LEN) {
        return ESP_ERR_INVALID_SIZE;
    }

    taskENTER_CRITICAL(&s_service_lock);
    if (ctx->service_task || ctx->ready || ctx->service) {
        taskEXIT_CRITICAL(&s_service_lock);
        return ESP_ERR_INVALID_STATE;
    }
    memset(ctx->device_sn, 0, sizeof(ctx->device_sn));
    if (sn_len > 0) {
        memcpy(ctx->device_sn, device_sn, sn_len);
    }
    taskEXIT_CRITICAL(&s_service_lock);

    if (!ctx->connection_events) {
        ctx->connection_events = xEventGroupCreate();
        if (!ctx->connection_events) {
            return ESP_ERR_NO_MEM;
        }
    }

    if (xTaskCreate(prv_service_task, "wifi_tcp_service",
                    WIFI_TCP_SERVICE_TASK_STACK, ctx,
                    WIFI_TCP_SERVICE_TASK_PRIO,
                    &ctx->service_task) != pdPASS) {
        ctx->service_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t wifi_tcp_start_provisioning(void)
{
    if (!wifi_tcp_is_ready()) {
        return ESP_ERR_INVALID_STATE;
    }
    return prv_service_post_event(&s_service_ctx, WIFI_TCP_EVENT_START, NULL);
}

esp_err_t wifi_tcp_stop_provisioning(void)
{
    if (!wifi_tcp_is_ready()) {
        return ESP_ERR_INVALID_STATE;
    }
    return prv_service_post_event(&s_service_ctx, WIFI_TCP_EVENT_STOP, NULL);
}

esp_err_t wifi_tcp_abort_connection(void)
{
    return prv_service_post_event(&s_service_ctx, WIFI_TCP_EVENT_ABORT, NULL);
}

bool wifi_tcp_is_ready(void)
{
    bool ready;

    taskENTER_CRITICAL(&s_service_lock);
    ready = s_service_ctx.ready;
    taskEXIT_CRITICAL(&s_service_lock);
    return ready;
}

bool wifi_tcp_is_provisioning(void)
{
    bool provisioning;

    taskENTER_CRITICAL(&s_service_lock);
    provisioning = s_service_ctx.provisioning;
    taskEXIT_CRITICAL(&s_service_lock);
    return provisioning;
}

bool wifi_tcp_is_connected(void)
{
    EventGroupHandle_t events = s_service_ctx.connection_events;

    return events &&
           ((xEventGroupGetBits(events) & WIFI_TCP_CONNECTED_BIT) != 0);
}

bool wifi_tcp_wait_connected(uint32_t timeout_ms)
{
    EventGroupHandle_t events = s_service_ctx.connection_events;
    TickType_t timeout_ticks;

    if (!events) {
        return false;
    }
    timeout_ticks = (timeout_ms == WIFI_TCP_WAIT_FOREVER)
        ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);

    EventBits_t bits = xEventGroupWaitBits(events, WIFI_TCP_CONNECTED_BIT,
                                           pdFALSE, pdTRUE, timeout_ticks);
    return (bits & WIFI_TCP_CONNECTED_BIT) != 0;
}

esp_err_t wifi_tcp_get_rssi(int8_t *rssi)
{
    if (!rssi) {
        return ESP_ERR_INVALID_ARG;
    }

    wifi_ap_record_t ap_info = {0};
    esp_err_t err = esp_wifi_sta_get_ap_info(&ap_info);
    if (err != ESP_OK) {
        return err;
    }

    *rssi = ap_info.rssi;
    return ESP_OK;
}
