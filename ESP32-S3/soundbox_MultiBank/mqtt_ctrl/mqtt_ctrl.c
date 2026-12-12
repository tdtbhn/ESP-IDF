#include <stdio.h>
#include "mqtt_ctrl.h"
#include "esp_timer.h"
#include "app_process.h"

static esp_mqtt_client_handle_t client = NULL;
static my_mqtt_message_t last_msg;
static bool msg_received = false;
static my_mqtt_init_t mqtt_cfg_local;

/* Reassembly state for MQTT_EVENT_DATA: esp-mqtt fires one event per fragment
 * when a message is longer than its internal buffer. Only the first fragment
 * (current_data_offset == 0) carries topic/topic_len; the rest carry data
 * only. We must stitch fragments back together before handing the message
 * off, otherwise large oneM2M payloads arrive truncated with an empty topic. */
static char *s_mqtt_asm_buf = NULL;
static size_t s_mqtt_asm_cap = 0;
static char s_mqtt_asm_topic[256] = {0};
static int s_mqtt_asm_topic_len = 0;

// ===== Soundbox MQTT service control (tach khoi wifi_ctrl) =====
static bool s_mqtt_started = false;
static bool s_mqtt_connected = false;
static esp_timer_handle_t s_mqtt_start_delay_timer = NULL;
static const uint64_t MQTT_START_DELAY_US = 3ULL * 1000000ULL;

bool mqtt_ctrl_started(void)
{
    return s_mqtt_started;
}

void mqtt_ctrl_set_started(bool started)
{
    s_mqtt_started = started;
}

bool mqtt_ctrl_connected(void)
{
    return s_mqtt_connected;
}

void mqtt_ctrl_set_connected(bool connected)
{
    s_mqtt_connected = connected;
}

// Timer 3s -> post yeu cau start MQTT vao process queue
static void mqtt_start_delay_cb(void *arg)
{
    (void)arg;
    app_msg_t m = { .src = MSG_SRC_WIFI };
    m.u.wifi.evt = WIFI_EVT_DELAYED_START_MQTT;
    if (!app_process_send(&m)) {
        ESP_LOGW(TAG_MQTT, "MQTT delay queue full, dropping start request");
    }
}

void mqtt_ctrl_schedule_delayed_start(void)
{
    if (s_mqtt_started) {
        return;
    }

    if (!s_mqtt_start_delay_timer) {
        esp_timer_create_args_t mqtt_delay_args = {
            .callback = mqtt_start_delay_cb,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "mqtt_delay",
            .skip_unhandled_events = true,
        };
        if (esp_timer_create(&mqtt_delay_args, &s_mqtt_start_delay_timer) != ESP_OK) {
            s_mqtt_start_delay_timer = NULL;
        }
    }
    if (s_mqtt_start_delay_timer) {
        if (esp_timer_is_active(s_mqtt_start_delay_timer)) {
            esp_timer_stop(s_mqtt_start_delay_timer);
        }
        ESP_LOGI(TAG_MQTT, "WiFi: delay 3s for AP Web teardown before starting MQTT...");
        esp_timer_start_once(s_mqtt_start_delay_timer, MQTT_START_DELAY_US);
    }
}

void mqtt_ctrl_cancel_delayed_start(void)
{
    if (s_mqtt_start_delay_timer && esp_timer_is_active(s_mqtt_start_delay_timer)) {
        esp_timer_stop(s_mqtt_start_delay_timer);
    }
    s_mqtt_started = false;
}

esp_err_t mqtt_ctrl_start(my_mqtt_init_t *cfg)
{
    if (s_mqtt_started) {
        return ESP_OK;
    }
    if (!cfg) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_LOGI(TAG_MQTT, "Starting MQTT (server=%s)...", cfg->server);
    esp_err_t err = my_mqtt_init(cfg);
    if (err == ESP_OK) {
        s_mqtt_started = true;
    }
    return err;
}

// Publish JSON len topic_pub da cau hinh (dung cho _report_result...)
void mqtt_ctrl_publish(const char *msg)
{
    my_mqtt_pub(mqtt_cfg_local.topic_pub, msg);
}

/**
 * @brief callback MQTT event handler
 *
 * @param handler_args
 * @param base
 * @param event_id
 * @param event_data
 */
static void my_mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    esp_mqtt_event_handle_t event = event_data;

    switch (event->event_id)
    {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG_MQTT, "Connected to broker: %s", mqtt_cfg_local.server);
        for (int i = 0; i < mqtt_cfg_local.topic_sub_count && i < MQTT_CTRL_MAX_SUB_TOPICS; ++i) {
            if (mqtt_cfg_local.topic_sub[i][0] == '\0') {
                continue;
            }
            esp_mqtt_client_subscribe(client, mqtt_cfg_local.topic_sub[i], 0);
            ESP_LOGI(TAG_MQTT, "Subscribed to topic: %s", mqtt_cfg_local.topic_sub[i]);
        }

        // Call the callback from the config struct if it's provided
        if (mqtt_cfg_local.on_connected_cb != NULL)
        {
            mqtt_cfg_local.on_connected_cb();
        }
        // Bao state machine (app_process): MQTT da ket noi broker
        mqtt_to_queue_raw("mqtt/event", strlen("mqtt/event"), "connected", strlen("connected"));
        break;

    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGW(TAG_ERROR, "MQTT disconnected! Reconnecting...");
        mqtt_to_queue_raw("mqtt/event", strlen("mqtt/event"), "disconnected", strlen("disconnected"));
        break;

    case MQTT_EVENT_DATA: {
        int total_len = event->total_data_len > 0 ? event->total_data_len : event->data_len;

        if (event->current_data_offset == 0) {
            // Start of a (possibly multi-fragment) message: (re)allocate the
            // assembly buffer and latch the topic, which only this first
            // fragment carries.
            free(s_mqtt_asm_buf);
            s_mqtt_asm_buf = (char *)malloc((size_t)total_len + 1);
            s_mqtt_asm_cap = s_mqtt_asm_buf ? (size_t)total_len : 0;
            if (!s_mqtt_asm_buf) {
                ESP_LOGE(TAG_ERROR, "MQTT_EVENT_DATA: OOM allocating %d bytes for message", total_len);
                break;
            }

            s_mqtt_asm_topic_len = event->topic_len < (int)sizeof(s_mqtt_asm_topic) - 1
                                        ? event->topic_len : (int)sizeof(s_mqtt_asm_topic) - 1;
            memcpy(s_mqtt_asm_topic, event->topic, s_mqtt_asm_topic_len);
            s_mqtt_asm_topic[s_mqtt_asm_topic_len] = '\0';
        }

        if (!s_mqtt_asm_buf) {
            // Assembly buffer failed to allocate (or state desynced) earlier
            // in this message; drop the rest of its fragments.
            break;
        }
        if ((size_t)event->current_data_offset + (size_t)event->data_len > s_mqtt_asm_cap) {
            ESP_LOGE(TAG_ERROR, "MQTT_EVENT_DATA: fragment out of bounds (offset=%d len=%d cap=%u), dropping message",
                     event->current_data_offset, event->data_len, (unsigned)s_mqtt_asm_cap);
            free(s_mqtt_asm_buf);
            s_mqtt_asm_buf = NULL;
            s_mqtt_asm_cap = 0;
            break;
        }
        memcpy(s_mqtt_asm_buf + event->current_data_offset, event->data, event->data_len);

        if (event->current_data_offset + event->data_len < total_len) {
            // More fragments still to come.
            break;
        }
        s_mqtt_asm_buf[total_len] = '\0';

        // ESP_LOGI(TAG_MQTT, "Message received:");
        // ESP_LOGI(TAG_MQTT, "  Topic: %.*s", s_mqtt_asm_topic_len, s_mqtt_asm_topic);
        // ESP_LOGI(TAG_MQTT, "  Data : %.*s", total_len, s_mqtt_asm_buf);

        // Safely copy data to the message buffer
        memset(&last_msg, 0, sizeof(last_msg));
        last_msg.topic_len = s_mqtt_asm_topic_len < (int)sizeof(last_msg.topic) ? s_mqtt_asm_topic_len : (int)sizeof(last_msg.topic) - 1;
        memcpy(last_msg.topic, s_mqtt_asm_topic, last_msg.topic_len);

        last_msg.payload_len = total_len < (int)sizeof(last_msg.payload) ? total_len : (int)sizeof(last_msg.payload) - 1;
        memcpy(last_msg.payload, s_mqtt_asm_buf, last_msg.payload_len);

        msg_received = true;
        // Day payload tho vao process queue; app_process boc tach va xu ly
        mqtt_to_queue_raw(s_mqtt_asm_topic, s_mqtt_asm_topic_len, s_mqtt_asm_buf, total_len);

        free(s_mqtt_asm_buf);
        s_mqtt_asm_buf = NULL;
        s_mqtt_asm_cap = 0;
        break;
    }

    case MQTT_EVENT_ERROR:
        ESP_LOGE(TAG_ERROR, "MQTT event error!");
        if (event->error_handle) {
            ESP_LOGE(TAG_ERROR, "Last error code: 0x%x", event->error_handle->error_type);
            ESP_LOGE(TAG_ERROR, "Last ESP-IDF error code: 0x%x", event->error_handle->esp_tls_last_esp_err);
        }
        break;

    default:
        break;
    }
}

esp_err_t my_mqtt_init(my_mqtt_init_t *cfg)
{
    mqtt_cfg_local = *cfg;

    if (client) {
        // Re-entering init while a previous client handle is still alive
        // (e.g. a WiFi drop/reconnect cycle re-ran bootstrap): tear it down
        // first so we never leak a duplicate esp-mqtt client/task.
        ESP_LOGW(TAG_MQTT, "my_mqtt_init: stale client handle found, stopping it first");
        esp_mqtt_client_stop(client);
        esp_mqtt_client_destroy(client);
        client = NULL;
    }

    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.hostname = cfg->server,
        .broker.address.transport = cfg->use_tls ? MQTT_TRANSPORT_OVER_SSL : MQTT_TRANSPORT_OVER_TCP,
        .broker.address.port = cfg->port,
        .credentials.username = cfg->username,
        .credentials.authentication.password = cfg->password,
        .session.keepalive = 30,
        .buffer.size = 4096,
        .buffer.out_size = 1024,
    };
    if (cfg->client_id[0] != '\0') {
        mqtt_cfg.credentials.client_id = cfg->client_id;
    }

    client = esp_mqtt_client_init(&mqtt_cfg);
    esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, my_mqtt_event_handler, NULL);

    esp_err_t ret = esp_mqtt_client_start(client);

    return ret;
}

/**
 * @brief Ngat ket noi va giai phong MQTT client
 */
esp_err_t my_mqtt_end(void)
{
    if (client == NULL)
    {
        ESP_LOGW(TAG_MQTT, "MQTT client not initialized, nothing to stop");
        return ESP_OK;
    }

    esp_err_t ret = esp_mqtt_client_stop(client);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG_ERROR, "Failed to stop MQTT client: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = esp_mqtt_client_destroy(client);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG_ERROR, "Failed to destroy MQTT client: %s", esp_err_to_name(ret));
        return ret;
    }

    client = NULL;
    s_mqtt_started = false;
    s_mqtt_connected = false;
    ESP_LOGI(TAG_MQTT, "MQTT client stopped and destroyed");
    return ESP_OK;
}

/**
 * @brief publish message
 *
 * @param topic
 * @param msg
 * @return message id on success (>=0), negative on failure
 */
int my_mqtt_pub(const char *topic, const char *msg)
{
    if (!client)
    {
        ESP_LOGE(TAG_ERROR, "MQTT client not initialized!");
        return -1;
    }

    int msg_id = esp_mqtt_client_publish(client, topic, msg, 0, 1, 0);
    if (msg_id >= 0)
        ESP_LOGI(TAG_MQTT, "Published -> topic: %s", topic);
    else
        ESP_LOGE(TAG_ERROR, "Failed to publish message!");
    return msg_id;
}

/**
 * @brief get received message (not processed in callback)
 *
 * @param out_msg
 * @return true
 * @return false
 */
bool my_mqtt_getmess(my_mqtt_message_t *out_msg)
{
    if (msg_received)
    {
        *out_msg = last_msg;
        msg_received = false;
        return true;
    }
    return false;
}
