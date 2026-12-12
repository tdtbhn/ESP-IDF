#pragma once

#include "mqtt_client.h"
#include "esp_log.h"
#include "string.h"
#include "stdbool.h"
#include "esp_event.h"

#ifdef __cplusplus
extern "C"
{
#endif

#define TAG_MQTT "[MY_MQTT]"
#define TAG_ERROR "[ERROR_MQTT]"

    typedef void (*mqtt_connected_cb_t)(void);

    // Generic, protocol-agnostic MQTT transport config. Any higher-level
    // module (agent/oneM2M, soundbox status reporting, ...) fills this in
    // with its own broker/credentials/topics - this file has no built-in
    // knowledge of any specific broker or topic scheme.
    #define MQTT_CTRL_MAX_SUB_TOPICS 2

    typedef struct
    {
        char server[128];
        int  port;
        bool use_tls;                // true = MQTT_TRANSPORT_OVER_SSL, false = plaintext TCP
        char client_id[128];         // empty = let esp-mqtt auto-generate one
        char username[128];
        char password[1024];
        char topic_pub[128];         // default publish topic used by mqtt_ctrl_publish()
        char topic_sub[MQTT_CTRL_MAX_SUB_TOPICS][256];
        int  topic_sub_count;        // number of entries in topic_sub[] to subscribe on connect
        mqtt_connected_cb_t on_connected_cb; // Callback for connection event
    } my_mqtt_init_t;

    typedef struct
    {
        char topic[256];
        int topic_len;
        char payload[512];
        int payload_len;
    } my_mqtt_message_t;

    /**
     * @brief initialize MQTT client
     *
     * @param struct init cfg
     */
    esp_err_t my_mqtt_init(my_mqtt_init_t *cfg);
    /**
     * @brief publish message
     *
     * @param topic
     * @param msg
     * @return message id on success (>=0), negative on failure
     */

    esp_err_t my_mqtt_end(void);
    int my_mqtt_pub(const char *topic, const char *msg);

    /**
     * @brief get received message (not processed in callback)
     *
     * @param out_msg
     * @return true
     * @return false
     */
    bool my_mqtt_getmess(my_mqtt_message_t *out_msg);

    // Trang thai da start / da ket noi broker
    bool mqtt_ctrl_started(void);
    void mqtt_ctrl_set_started(bool started);
    bool mqtt_ctrl_connected(void);
    void mqtt_ctrl_set_connected(bool connected);

    // app_process goi khi state machine quyet dinh start MQTT:
    // hen gio 3s (cho AP Web teardown) -> post WIFI_EVT_DELAYED_START_MQTT vao process queue
    void mqtt_ctrl_schedule_delayed_start(void);

    // app_process goi khi wifi mat ket noi: huy timer delay dang cho + danh dau chua start
    void mqtt_ctrl_cancel_delayed_start(void);

    // app_process goi khi da co day du thong tin ket noi (server/credentials/topics):
    // start MQTT client (my_mqtt) voi bo thong so cfg
    esp_err_t mqtt_ctrl_start(my_mqtt_init_t *cfg);

    // Publish JSON len topic_pub da cau hinh trong cfg truyen cho mqtt_ctrl_start()
    void mqtt_ctrl_publish(const char *msg);

#ifdef __cplusplus
}
#endif
