#include "agent.h"
#include "message_json.h"
#include "handler_mqtt.h"
#include "my_mqtt.h"
#include "freertos/task.h"

char *deviceName = NULL;
char *deviceID = NULL;
char *token = NULL;
char *appNameGlobal = NULL;



static OneIoT_FlowContext_t flow_ctx = {
    .current_state = STATE_IDLE,
    .aeid = {0},
    .last_request_time = 0,
    .retry_count = 0,
    .received_response = false
};

/**
 * @brief function to pair payment speaker with backend using device SN
 * 
 * @param serialSP 
 */
void pair_payment_speaker(const char *serialSP)
{
    int retry_count = 0;
    const int MAX_RETRIES = 7;
    const int RETRY_DELAY_MS = 15000;

    ESP_LOGI("PAIR", "Start pairing...");

    while (retry_count < MAX_RETRIES)
    {
        if (is_wifi_connected) 
        {
            vTaskDelay(pdMS_TO_TICKS(2000));
            
            // Step 1: HTTP request
            char *response_buffer = NULL;
            esp_err_t http_result = http_request_device_info(URL, serialSP, &response_buffer);
            
            if (http_result != ESP_OK) {
                ESP_LOGE("PAIR", "HTTP request failed: %s", esp_err_to_name(http_result));
                if (response_buffer) free(response_buffer);
                retry_count++;
                vTaskDelay(pdMS_TO_TICKS(RETRY_DELAY_MS));
                continue;
            }

            // Step 2: Parse JSON
            esp_err_t json_result = parse_device_info_json(response_buffer);
            free(response_buffer);

            if (json_result == ESP_OK) {
                ESP_LOGI("PAIR", "Pairing success!");
                return;
            } else {
                ESP_LOGE("PAIR", "JSON parse failed");
                retry_count += 2;
                vTaskDelay(pdMS_TO_TICKS(30000));
                continue;
            }
        }
        else
        {
            ESP_LOGW("PAIR", "WiFi not connected");
        }

        retry_count++;
        ESP_LOGI("PAIR", "Retry %d/%d", retry_count, MAX_RETRIES);
        vTaskDelay(pdMS_TO_TICKS(RETRY_DELAY_MS));
    }

    ESP_LOGE("PAIR", "Pairing failed after max retries");
}



// HTTP request function
esp_err_t http_request_device_info(const char *_url, const char *device_sn, char **response_buffer)
{
    char url[256];
    snprintf(url, sizeof(url), "%s%s", _url, device_sn);

    ESP_LOGI("HTTP", "Requesting URL: %s", url);

    esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 10000,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        ESP_LOGE("HTTP", "Failed to init HTTP client");
        return ESP_FAIL;
    }

    // Set headers
    esp_http_client_set_header(client, "apikey", "$2a$10$3RxxKElZKg2wcTtSfHOMMuBRps.7GzNUDzb0LnrxxJsAkKxgzxSO.");
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "Accept", "application/json");
    esp_http_client_set_header(client, "User-Agent", "PaymentSpeaker/1.0");

    // Open connection
    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGE("HTTP", "Failed to open connection: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        return err;
    }

    // Fetch headers
    int content_length = esp_http_client_fetch_headers(client);
    if (content_length < 0) {
        ESP_LOGE("HTTP", "Failed to fetch headers");
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    int status_code = esp_http_client_get_status_code(client);
    ESP_LOGI("HTTP", "Status = %d", status_code);

    if (status_code != 200) {
        ESP_LOGE("HTTP", "HTTP Status: %d, expected 200", status_code);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    // Allocate buffer
    *response_buffer = malloc(MAX_HTTP_OUTPUT_BUFFER);
    if (!*response_buffer) {
        ESP_LOGE("HTTP", "Malloc failed");
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_ERR_NO_MEM;
    }

    // Read response body
    int total_read = 0;
    int read_len;
    while ((read_len = esp_http_client_read_response(client,
            *response_buffer + total_read,
            MAX_HTTP_OUTPUT_BUFFER - total_read - 1)) > 0)
    {
        total_read += read_len;
    }

    (*response_buffer)[total_read] = '\0';
    ESP_LOGI("HTTP", "Total bytes read: %d", total_read);
    ESP_LOGI("HTTP", "Response: %s", *response_buffer);

    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    return ESP_OK;
}

// JSON parse function
esp_err_t parse_device_info_json(const char *json_str)
{
    if (!json_str) {
        ESP_LOGE("JSON", "Invalid JSON string");
        return ESP_FAIL;
    }

    cJSON *doc = cJSON_Parse(json_str);
    if (doc == NULL) {
        ESP_LOGE("JSON", "Parse failed");
        return ESP_FAIL;
    }

    cJSON *status = cJSON_GetObjectItem(doc, "status");
    int statusValue = -1;

    if (cJSON_IsNumber(status))
        statusValue = status->valueint;
    else if (cJSON_IsString(status))
        statusValue = atoi(status->valuestring);

    ESP_LOGI("JSON", "Status = %d", statusValue);

    if (statusValue != 0) {
        ESP_LOGE("JSON", "API returned error status: %d", statusValue);
        cJSON_Delete(doc);
        return ESP_FAIL;
    }

    cJSON *data = cJSON_GetObjectItem(doc, "data");
    if (!data) {
        ESP_LOGE("JSON", "No data in response");
        cJSON_Delete(doc);
        return ESP_FAIL;
    }

    cJSON *iotDeviceName = cJSON_GetObjectItem(data, "iotDeviceName");
    cJSON *iotDeviceId = cJSON_GetObjectItem(data, "iotDeviceId");
    cJSON *iotToken = cJSON_GetObjectItem(data, "iotToken");
    cJSON *appName = cJSON_GetObjectItem(data, "appName");

    if (cJSON_IsString(iotDeviceName)) {
        free(deviceName);
        deviceName = strdup(iotDeviceName->valuestring);
        ESP_LOGI("JSON", "Device Name: %s", deviceName);
    }

    if (cJSON_IsString(iotDeviceId)) {
        free(deviceID);
        deviceID = strdup(iotDeviceId->valuestring);
        ESP_LOGI("JSON", "Device ID: %s", deviceID);
    }

    if (cJSON_IsString(iotToken)) {
        free(token);
        token = strdup(iotToken->valuestring);
        ESP_LOGI("JSON", "Token: %s", token);
    }

    if (cJSON_IsString(appName)) {
        free(appNameGlobal);
        appNameGlobal = strdup(appName->valuestring);
        ESP_LOGI("JSON", "App Name: %s", appNameGlobal);
    }

    cJSON_Delete(doc);
    return ESP_OK;
}


/**
 * @brief Publish MQTT request and inject rqi if missing
 */
static void mqtt_publish_request(const char *payload, const char *topic)
{
    if (!payload || !topic) {
        ESP_LOGE("OneIoT", "Invalid payload or topic");
        return;
    }
    
    // Parse and inject RQI if missing
    cJSON *root = cJSON_Parse(payload);
    if (root) {
        cJSON *rqi_obj = cJSON_GetObjectItem(root, "rqi");
        
        // If rqi is empty or missing, generate one
        if (!rqi_obj || (rqi_obj->valuestring && strlen(rqi_obj->valuestring) == 0)) {
            char rqi[64];
            snprintf(rqi, sizeof(rqi), "req_%lu_%d", xTaskGetTickCount(), flow_ctx.retry_count);
            
            if (!rqi_obj) 
            {
                cJSON_AddStringToObject(root, "rqi", rqi);
            } 
            else 
            {
                cJSON_ReplaceItemInObject(root, "rqi", cJSON_CreateString(rqi));
            }
            
            // Serialize back to string
            char *modified_payload = cJSON_Print(root);
            ESP_LOGD("OneIoT", "Publishing with RQI: %s", rqi);
            my_mqtt_pub(topic, modified_payload);
            free(modified_payload);
        } 
        else 
        {
            ESP_LOGD("OneIoT", "Publishing to topic: %s", topic);
            my_mqtt_pub(topic, payload);
        }
        
        cJSON_Delete(root);
    } else {
        ESP_LOGE("OneIoT", "Failed to parse payload JSON, publishing as-is");
        my_mqtt_pub(topic, payload);
    }
    
    flow_ctx.last_request_time = xTaskGetTickCount();
    flow_ctx.received_response = false;
}

/**
 * @brief Initialize OneIoT platform flow
 */
void oneiot_platform_init(void)
{
    ESP_LOGI("OneIoT", "Starting platform initialization");
    
    // Initialize with device info from API
    if (!deviceID) {
        ESP_LOGE("OneIoT", "Device ID not available");
        flow_ctx.current_state = STATE_IDLE;
        return ;
    }
    
    
    flow_ctx.current_state = STATE_CREATING_AE;
    flow_ctx.retry_count = 0;
    memset(flow_ctx.aeid, 0, sizeof(flow_ctx.aeid));
    
    ESP_LOGI("OneIoT", "Platform init complete. State: %d", flow_ctx.current_state);
}

/**
 * @brief Process OneIoT platform flow
 */
int oneiot_platform_process(void)
{
    if (flow_ctx.current_state == STATE_IDLE || flow_ctx.current_state == STATE_READY) 
    {
        return 0;
    }
    
    // Timeout check
    if (flow_ctx.last_request_time > 0) 
    {
        if (!flow_ctx.received_response) 
        {
            flow_ctx.retry_count++;
            ESP_LOGW("OneIoT", "Request timeout, retry %d, state: %d", flow_ctx.retry_count, flow_ctx.current_state);
            
            if (flow_ctx.retry_count > 10) 
            {
                ESP_LOGE("OneIoT", "Max retries exceeded at state %d", flow_ctx.current_state);
                flow_ctx.current_state = STATE_IDLE;
                return 0;
            }
            vTaskDelay(pdMS_TO_TICKS(2000));
            // Reset and retry
            flow_ctx.received_response = false;
        }
    }
    
    char payload[2048];
    int result = 0;
    
    switch (flow_ctx.current_state) 
    {
        case STATE_CREATING_AE:
            ESP_LOGI("OneIoT", "STATE: Creating AE");
            result = PlatformMessenger_Request_Create_AEID(payload, sizeof(payload));
            if (result == 0) 
            {
                char topic[MQTT_TOPIC_MAX_LEN];
                snprintf(topic, sizeof(topic), "/oneM2M/req/%s/in-cse/json", deviceID);
                mqtt_publish_request(payload, topic);
                flow_ctx.current_state = STATE_WAITING_AE;
            } 
            else 
            {
                ESP_LOGE("OneIoT", "Failed to create AE payload: %d", result);
            }
            break;
            
        case STATE_RETRIEVING_AE:
            ESP_LOGI("OneIoT", "STATE: Retrieving AE");
            result = PlatformMessenger_Request_Retrieve_AEID(payload, sizeof(payload));
            if (result == 0) 
            {
                char topic[MQTT_TOPIC_MAX_LEN];
                snprintf(topic, sizeof(topic), "/oneM2M/req/%s/in-cse/json", deviceID);
                mqtt_publish_request(payload, topic);
                flow_ctx.current_state = STATE_WAITING_AE_RETRIEVE;
            }
            break;
            
        case STATE_CREATING_CNT_PLATFORM:
            ESP_LOGI("OneIoT", "STATE: Creating platform container");
            result = PlatformMessenger_Request_Create_Container_Platform(payload, sizeof(payload));
            if (result == 0) {
                char topic[MQTT_TOPIC_MAX_LEN];
                snprintf(topic, sizeof(topic), "/oneM2M/req/%s/in-cse/json", flow_ctx.aeid);
                mqtt_publish_request(payload, topic);
                flow_ctx.current_state = STATE_WAITING_CNT_PLATFORM;
            }
            break;
            
        case STATE_CREATING_CNT_APPLICATION:
            ESP_LOGI("OneIoT", "STATE: Creating app container");
            result = PlatformMessenger_Request_Create_Container_Application(payload, sizeof(payload));
            if (result == 0) 
            {
                char topic[MQTT_TOPIC_MAX_LEN];
                snprintf(topic, sizeof(topic), "/oneM2M/req/%s/in-cse/json", flow_ctx.aeid);
                mqtt_publish_request(payload, topic);
                flow_ctx.current_state = STATE_WAITING_CNT_APPLICATION;
            }
            break;
            
        case STATE_CREATING_SUB_PLATFORM:
            ESP_LOGI("OneIoT", "STATE: Creating platform subscription");
            result = PlatformMessenger_Request_Create_Subscription_Platform(payload, sizeof(payload));
            if (result == 0) 
            {
                char topic[MQTT_TOPIC_MAX_LEN];
                snprintf(topic, sizeof(topic), "/oneM2M/req/%s/in-cse/json", flow_ctx.aeid);
                mqtt_publish_request(payload, topic);
                flow_ctx.current_state = STATE_WAITING_SUB_PLATFORM;
            }
            break;
            
        case STATE_CREATING_SUB_APPLICATION:
            ESP_LOGI("OneIoT", "STATE: Creating app subscription");
            result = PlatformMessenger_Request_Create_Subscription_Application(payload, sizeof(payload));

            if (result == 0) 
            {
                char topic[MQTT_TOPIC_MAX_LEN];
                snprintf(topic, sizeof(topic), "/oneM2M/req/%s/in-cse/json", flow_ctx.aeid);
                mqtt_publish_request(payload, topic);
                flow_ctx.current_state = STATE_WAITING_SUB_APPLICATION;
            }
            break;
            
        default:
            break;
    }

    return 1;
}

/**
 * @brief Handle MQTT response for platform flow
 */
void oneiot_handle_response(const void *response)
{
    if (!response) return;
    
    // Parse JSON response
    const char *json_str = (const char *)response;
    cJSON *root = cJSON_Parse(json_str);
    
    if (!root) {
        return;
    }
    
    // Extract RSC (Response Status Code)
    cJSON *rsc_obj = cJSON_GetObjectItem(root, "rsc");
    int rsc = rsc_obj ? rsc_obj->valueint : -1;
    
    // Extract error message if present
    cJSON *pc_obj = cJSON_GetObjectItem(root, "pc");
    const char *error_msg = pc_obj && pc_obj->valuestring ? pc_obj->valuestring : "Unknown error";
    
    ESP_LOGI("OneIoT", "Response RSC: %d, State: %d", rsc, flow_ctx.current_state);
    
    // Handle special case: RSC 4105 = "Already exists/registered"
    // This is acceptable for container/subscription creation - just proceed to next state
    if (rsc == 4105) {
        if (flow_ctx.current_state == STATE_WAITING_AE) {
            ESP_LOGI("OneIoT", "AE already exists, proceeding to retrieve");
            flow_ctx.received_response = true;
            flow_ctx.retry_count = 0;
            flow_ctx.current_state = STATE_RETRIEVING_AE;
            cJSON_Delete(root);
            return;
        }
        // For container/subscription creation, treat 4105 (already exists) as success
        else if (flow_ctx.current_state == STATE_WAITING_CNT_PLATFORM ||
                 flow_ctx.current_state == STATE_WAITING_CNT_APPLICATION ||
                 flow_ctx.current_state == STATE_WAITING_SUB_PLATFORM ||
                 flow_ctx.current_state == STATE_WAITING_SUB_APPLICATION) 
                 {
            ESP_LOGI("OneIoT", "Resource already exists (4105), proceeding to next state");
            flow_ctx.received_response = true;
            flow_ctx.retry_count = 0;
            // Will be handled in state transitions below
        } 
        else 
        {
            ESP_LOGW("OneIoT", "RSC 4105 (Already exists) in state %d", flow_ctx.current_state);
        }
    }
    // Check if response is successful or acceptable
    // 2000-2999: Success codes, or 4105 for resource existence cases
    bool is_success = (rsc >= 2000 && rsc < 3000) || (rsc == 4105);
    
    if (!is_success) {
        ESP_LOGE("OneIoT", "Response failed: RSC=%d, %s", rsc, error_msg);
        cJSON_Delete(root);
        // Stay in current waiting state, will retry on timeout
        return;
    }
    
    flow_ctx.received_response = true;
    flow_ctx.retry_count = 0;
    
    // Extract AEID or resource ID from response if present
    cJSON *pc_val = cJSON_GetObjectItem(root, "pc");
    if (pc_val && pc_val->type == cJSON_Object) 
    {
        // Try to find resource identifier
        cJSON *ae_obj = cJSON_GetObjectItemCaseSensitive(pc_val, "m2m:ae");
        cJSON *cnt_obj = cJSON_GetObjectItemCaseSensitive(pc_val, "m2m:cnt");
        cJSON *sub_obj = cJSON_GetObjectItemCaseSensitive(pc_val, "m2m:sub");
        
        cJSON *ri_obj = NULL;
        if (ae_obj) ri_obj = cJSON_GetObjectItem(ae_obj, "ri");
        else if (cnt_obj) ri_obj = cJSON_GetObjectItem(cnt_obj, "ri");
        else if (sub_obj) ri_obj = cJSON_GetObjectItem(sub_obj, "ri");
        
        if (ri_obj && ri_obj->valuestring) 
        {
            // ONLY update aeid if this is an AE response (device ID)
            // Container and subscription IDs should NOT overwrite the device ID
            if (ae_obj) 
            {
                strncpy(flow_ctx.aeid, ri_obj->valuestring, sizeof(flow_ctx.aeid) - 1);
                // Update global device config so subsequent requests use correct AEID
                PlatformMessenger_Update_AEID(ri_obj->valuestring);
                ESP_LOGI("OneIoT", "Got AEID: %s", flow_ctx.aeid);
            } 
            else 
            {
                // For containers/subscriptions, just log the ID but don't change aeid
                ESP_LOGI("OneIoT", "Got Resource ID: %s", ri_obj->valuestring);
            }
        }
    }
    
    // State transitions
    switch (flow_ctx.current_state) 
    {
        case STATE_WAITING_AE:
            // If already registered, move to retrieve state to get AEID
            if (rsc == 4105) 
            {
                ESP_LOGI("OneIoT", "AE already exists, proceeding to retrieve");
                flow_ctx.current_state = STATE_RETRIEVING_AE;
            } 
            else 
            {
                flow_ctx.current_state = STATE_RETRIEVING_AE;
            }
            break;
        case STATE_WAITING_AE_RETRIEVE:
            flow_ctx.current_state = STATE_CREATING_CNT_PLATFORM;
            break;
        case STATE_WAITING_CNT_PLATFORM:
            flow_ctx.current_state = STATE_CREATING_CNT_APPLICATION;
            break;
        case STATE_WAITING_CNT_APPLICATION:
            flow_ctx.current_state = STATE_CREATING_SUB_PLATFORM;
            break;
        case STATE_WAITING_SUB_PLATFORM:
            flow_ctx.current_state = STATE_CREATING_SUB_APPLICATION;
            break;
        case STATE_WAITING_SUB_APPLICATION:
            flow_ctx.current_state = STATE_READY;
            ESP_LOGI("OneIoT", "Platform setup complete! Ready to send telemetry");
            break;
        default:
            break;
    }
    
    cJSON_Delete(root);
}

/**
 * @brief Check if platform is ready
 */
bool oneiot_is_ready(void)
{
    return flow_ctx.current_state == STATE_READY;
}


/*
message connected to backend, send initial status update
    {
        “deviceId”: “S91946ca2-a01a-4439-bfb0-d9a72e855022”,
        “deviceName”: “ONEHome_VirtualDevice_tOkx_1741885500131”,
        “status”: “connected”,
        “resetFactory”: “0”,
        “macWifi”: “24:6f:28:2a:51:40”,
        “uid”: “130284613000003246f282a514111”,
        “wifiSsid”: “SmartHome”,
        “ipLocal”: “192.168.77.140”,
        “firmwareVersion”: “1.0.0”,
        “volumeSpeaker”: 1,
        “cellularBrand”: “Vinaphone”,
        “batterPer”: 20,
        “batterLevel”: “”,
        “networkRssi”: -30,
        “networkMode”: “”,
        “Model”: “PlaymentSpeaker01”,
        “ModelDevice”: “”,
        “buildTime”: “1734693161”,
        “buzzerState”: {
        “state”: 1,
        “volume”: 1
        },
        “brandName”:“default"
        “voiceVersion”:“default"
    }
*/
// void send_status_connected(void)
// {
//     // create rqi random 

//     cJSON *root = cJSON_CreateObject();

//     cJSON_AddStringToObject(root, "deviceId", deviceID ? deviceID : "NULL");
//     cJSON_AddStringToObject(root, "deviceName", deviceName ? deviceName : "NULL");
//     cJSON_AddStringToObject(root, "status", "connected");
//     cJSON_AddStringToObject(root, "resetFactory", "0");
//     cJSON_AddStringToObject(root, "macWifi", "24:6f:28:2a:51:40");
//     cJSON_AddStringToObject(root, "uid", "130284613000003246f282a514111");
//     cJSON_AddStringToObject(root, "wifiSsid", "SmartHome");
//     cJSON_AddStringToObject(root, "ipLocal", "192.168.77.140");
//     cJSON_AddStringToObject(root, "firmwareVersion", "1.0.0");
//     cJSON_AddNumberToObject(root, "volumeSpeaker", 1);
//     cJSON_AddStringToObject(root, "cellularBrand", "Vinaphone");
//     cJSON_AddNumberToObject(root, "batterPer", 20);
//     cJSON_AddStringToObject(root, "batterLevel", "");
//     cJSON_AddNumberToObject(root, "networkRssi", -30);
//     cJSON_AddStringToObject(root, "networkMode", "");
//     cJSON_AddStringToObject(root, "Model", "PlaymentSpeaker01");
//     cJSON_AddStringToObject(root, "ModelDevice", "");
//     cJSON_AddStringToObject(root, "buildTime", "1734693161");
//     cJSON_AddItemToObject(root, "buzzerState", buzzerState);
//     cJSON_AddStringToObject(root, "brandName", "default");
//     cJSON_AddStringToObject(root, "voiceVersion", "default");


    


// }