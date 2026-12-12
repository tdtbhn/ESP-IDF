/**
 * @file plug_control.c
 * @brief Plug control module implementation
 */

#include "plug_control.h"
#include "app_config.h"
#include "my_mqtt.h"
#include "system_led.h"
#include "cJSON.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "[PLUG]";

/* ================== MQTT CALLBACKS ================== */

/**
 * @brief MQTT connected callback - Update system LED
 */
static void mqtt_connected_callback(void)
{
    ESP_LOGI(TAG, "MQTT connected - Updating LED status");
    system_led_update_status(true, true);
}

/**
 * @brief MQTT disconnected callback - Update system LED
 */
static void mqtt_disconnected_callback(void)
{
    ESP_LOGW(TAG, "MQTT disconnected - Updating LED status");
    system_led_update_status(true, false);
}

/* ================== GLOBAL VARIABLES ================== */
plug_flags_t g_plug_flags = {
    .flag_plug_1 = 0,
    .flag_plug_2 = 0,
    .flag_plug_3 = 0};

QueueHandle_t g_mqtt_queue = NULL;

/* ================== MQTT CONFIG ================== */
static my_mqtt_init_t mqtt_cfg = {
    .server = MQTT_BROKER,
    .topic_pub = MQTT_TOPIC_PUB,
    .topic_sub = MQTT_TOPIC_SUB,
    .on_connected_cb = mqtt_connected_callback,
    .on_disconnected_cb = mqtt_disconnected_callback};

void Plug_Init(void)
{
    // Initialize plug GPIOs
    gpio_set_direction(_PLUG_1, GPIO_MODE_OUTPUT);
    gpio_set_direction(_PLUG_2, GPIO_MODE_OUTPUT);
    gpio_set_direction(_PLUG_3, GPIO_MODE_OUTPUT);

    // Set all plugs to OFF initially
    gpio_set_level(_PLUG_1, 0);
    gpio_set_level(_PLUG_2, 0);
    gpio_set_level(_PLUG_3, 0);
}

/**
 * @brief Set the plug state
 *
 * @param plug
 * @param state
 */
void Plug_Set(plug_id_t plug, plug_state_t state)
{
    switch (plug)
    {
    case PLUG_1:
        gpio_set_level(_PLUG_1, state);

        break;
    case PLUG_2:
        gpio_set_level(_PLUG_2, state);

        break;
    case PLUG_3:
        gpio_set_level(_PLUG_3, state);

        break;
    default:
        ESP_LOGW(TAG, "Invalid plug ID");
        break;
    }
}

/**
 * @brief Get the plug name object
 * @param plug
 * @return const char*
 */
static const char *get_plug_name(plug_id_t plug)
{
    switch (plug)
    {
    case PLUG_1:
        return "plug_1";
    case PLUG_2:
        return "plug_2";
    case PLUG_3:
        return "plug_3";
    default:
        return NULL;
    }
}

/**
 * @brief Initialize plug control module
 * @details Creates MQTT queue and initializes MQTT
 * @return esp_err_t
 */
esp_err_t plug_control_init(void)
{
    // Create MQTT queue
    g_mqtt_queue = xQueueCreate(MQTT_QUEUE_SIZE, sizeof(mqtt_msg_t));
    if (g_mqtt_queue == NULL)
    {
        ESP_LOGE(TAG, "Failed to create MQTT queue");
        return ESP_FAIL;
    }

    // Initialize MQTT
    esp_err_t err = my_mqtt_init(&mqtt_cfg);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "MQTT init failed");
        return err;
    }

    ESP_LOGI(TAG, "Plug control initialized");
    return ESP_OK;
}

/**
 * @brief Send command to MQTT task
 * @details Sends plug command to MQTT queue for publishing
 * @param plug
 * @param state
 */
void plug_send_command(plug_id_t plug, plug_state_t state)
{
    mqtt_msg_t msg = {
        .plug = plug,
        .state = state};

    if (xQueueSend(g_mqtt_queue, &msg, pdMS_TO_TICKS(100)) != pdTRUE)
    {
        ESP_LOGW(TAG, "MQTT queue full, message dropped");
    }
}
/**
 * @brief Publish plug state to MQTT
 * @details Constructs JSON message and publishes to MQTT topic
 * @param plug
 * @param state
 */
void plug_publish_mqtt(plug_id_t plug, plug_state_t state)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL)
    {
        ESP_LOGE(TAG, "Failed to create JSON object");
        return;
    }

    cJSON *data = cJSON_CreateObject();
    if (data == NULL)
    {
        ESP_LOGE(TAG, "Failed to create data JSON object");
        cJSON_Delete(root);
        return;
    }

    const char *plug_name = get_plug_name(plug);
    if (plug_name == NULL)
    {
        cJSON_Delete(root);
        cJSON_Delete(data);
        ESP_LOGE(TAG, "Invalid plug");
        return;
    }

    // Build JSON: {"type":"control","data":{"plug":"plug_1","status":"on"}}
    cJSON_AddStringToObject(root, "type", "control");
    cJSON_AddStringToObject(data, "plug", plug_name);
    cJSON_AddStringToObject(data, "status", state == STATE_ON ? "on" : "off");
    cJSON_AddItemToObject(root, "data", data);

    char *json_str = cJSON_PrintUnformatted(root);
    if (json_str != NULL)
    {
        ESP_LOGI(TAG, "Publishing: %s", json_str);
        my_mqtt_pub(mqtt_cfg.topic_pub, json_str);
        free(json_str);
    }

    cJSON_Delete(root);
}

/**
 * @brief Set plug flag state
 * @details Updates the global plug flags based on plug ID and state
 * @param plug
 * @param state
 * @return * void
 */
void plug_set_flag(plug_id_t plug, plug_state_t state)
{
    switch (plug)
    {
    case PLUG_1:
        g_plug_flags.flag_plug_1 = state;
        break;
    case PLUG_2:
        g_plug_flags.flag_plug_2 = state;
        break;
    case PLUG_3:
        g_plug_flags.flag_plug_3 = state;
        break;
    default:
        break;
    }
}

/**
 * @brief Set all plug flags to a specific state
 * @details Updates all plug flags in the global structure
 * @param state
 * @return * void
 */
void plug_set_all_flags(plug_state_t state)
{
    g_plug_flags.flag_plug_1 = state;
    g_plug_flags.flag_plug_2 = state;
    g_plug_flags.flag_plug_3 = state;
}

/**
 * @brief MQTT task to process and publish messages
 * @details Waits for messages on the MQTT queue and publishes them
 * @param arg
 */
void mqtt_task(void *arg)
{
    ESP_LOGI(TAG, "MQTT task started");
    mqtt_msg_t msg;

    while (1)
    {
        if (xQueueReceive(g_mqtt_queue, &msg, portMAX_DELAY) == pdTRUE)
        {
            // Control the physical plug and LED
            Plug_Set(msg.plug, msg.state);

            // Publish to MQTT
            plug_publish_mqtt(msg.plug, msg.state);

            vTaskDelay(pdMS_TO_TICKS(50)); // Small delay between publishes
        }
    }

    vTaskDelete(NULL);
}

/**
 * @brief Parse incoming MQTT message and control plug
 * @details Parses JSON format: {"type":"control","data":{"plug":"plug_1","status":"on"}}
 * @param payload MQTT message payload
 */
static void process_mqtt_message(const char *payload)
{
    cJSON *root = cJSON_Parse(payload);
    if (root == NULL)
    {
        ESP_LOGW(TAG, "Failed to parse JSON");
        return;
    }

    cJSON *type = cJSON_GetObjectItem(root, "type");
    if (type == NULL || !cJSON_IsString(type))
    {
        ESP_LOGW(TAG, "Missing or invalid 'type' field");
        cJSON_Delete(root);
        return;
    }

    // Only process control messages
    if (strcmp(type->valuestring, "control") != 0)
    {
        cJSON_Delete(root);
        return;
    }

    cJSON *data = cJSON_GetObjectItem(root, "data");
    if (data == NULL || !cJSON_IsObject(data))
    {
        ESP_LOGW(TAG, "Missing or invalid 'data' field");
        cJSON_Delete(root);
        return;
    }

    cJSON *plug_obj = cJSON_GetObjectItem(data, "plug");
    cJSON *status_obj = cJSON_GetObjectItem(data, "status");

    if (plug_obj == NULL || !cJSON_IsString(plug_obj) ||
        status_obj == NULL || !cJSON_IsString(status_obj))
    {
        ESP_LOGW(TAG, "Missing or invalid 'plug' or 'status' field");
        cJSON_Delete(root);
        return;
    }

    // Parse plug ID
    plug_id_t plug;
    if (strcmp(plug_obj->valuestring, "plug_1") == 0)
    {
        plug = PLUG_1;
    }
    else if (strcmp(plug_obj->valuestring, "plug_2") == 0)
    {
        plug = PLUG_2;
    }
    else if (strcmp(plug_obj->valuestring, "plug_3") == 0)
    {
        plug = PLUG_3;
    }
    else
    {
        ESP_LOGW(TAG, "Unknown plug: %s", plug_obj->valuestring);
        cJSON_Delete(root);
        return;
    }

    // Parse state
    plug_state_t state;
    if (strcmp(status_obj->valuestring, "on") == 0)
    {
        state = STATE_ON;
    }
    else if (strcmp(status_obj->valuestring, "off") == 0)
    {
        state = STATE_OFF;
    }
    else
    {
        ESP_LOGW(TAG, "Unknown status: %s", status_obj->valuestring);
        cJSON_Delete(root);
        return;
    }

    // Control plug and LED
    ESP_LOGI(TAG, "MQTT Command: %s -> %s", plug_obj->valuestring, status_obj->valuestring);
    Plug_Set(plug, state);
    plug_set_flag(plug, state);

    cJSON_Delete(root);
}

/**
 * @brief MQTT receiver task - Process incoming MQTT messages from web
 * @details Continuously checks for incoming MQTT messages and controls plugs/LEDs
 * @param arg Task argument (unused)
 */
void mqtt_receiver_task(void *arg)
{
    ESP_LOGI(TAG, "MQTT receiver task started");
    my_mqtt_message_t mqtt_msg;

    while (1)
    {
        if (my_mqtt_getmess(&mqtt_msg))
        {
            ESP_LOGI(TAG, "Received from web: %.*s", mqtt_msg.payload_len, mqtt_msg.payload);
            process_mqtt_message(mqtt_msg.payload);
        }

        vTaskDelay(pdMS_TO_TICKS(100)); // Check every 100ms
    }

    vTaskDelete(NULL);
}
