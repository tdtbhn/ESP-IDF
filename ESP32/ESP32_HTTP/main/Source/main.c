
#include "my_wifi.h"
#include "cJSON.h"
#include "my_mqtt.h"
#include "message_json.h"

#include "lib_sdcard.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "agent.h"
#include "esp_timer.h"
#include <string.h>

#define SSID "thang"
#define PASSWORD "11122004"
#define SN_DEVICE "7000C471F000930"

// char* mqtt_server = "oneiot.com.vn";
// int mqtt_port = 2007;

int is_wifi_connected = 0;

/**
 * @brief Platform-specific implementation to get current time in milliseconds
 * Uses ESP-IDF's esp_timer which counts microseconds since startup
 * @return Current timestamp in milliseconds
 */
uint32_t Platform_Get_Millis(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

void init(void);

void pair_payment_speaker_task(void *param);
void initialization_task(void *param);
void telemetry_task(void *param);


void app_main(void)
{

    // Initialize WiFi on main task
    ESP_LOGI("main", "Initializing WiFi...");
    esp_err_t res = wifi_init_sta(SSID, PASSWORD);
    if (res != ESP_OK) {
        is_wifi_connected = 0;
        ESP_LOGE("main", "Failed to initialize WiFi: %s", esp_err_to_name(res));
        return;
    }
    else 
    {
        is_wifi_connected = 1;
        ESP_LOGI("main", "WiFi initialized successfully");
    }

    // Create separate task for pairing and MQTT initialization
    // Use 24KB stack for blocking operations (HTTP, JSON parsing, MQTT, OneIoT flow)
    xTaskCreate(initialization_task, "init_task", 24576, NULL, 5, NULL);
    
    while(1) {
        vTaskDelay(1000 / portTICK_PERIOD_MS);
    }
}


void initialization_task(void *param)
{
    ESP_LOGI("init_task", "Started");
    
    // Wait a bit for WiFi to stabilize
    vTaskDelay(pdMS_TO_TICKS(1000));
    ESP_LOGI("init_task", "Proceeding after WiFi delay");

    // Step 1: Pairing - Get device info from API
    ESP_LOGI("init_task", "Starting pairing...");
    pair_payment_speaker(SN_DEVICE);

    // Verify pairing success
    if (!deviceID || !token) {
        ESP_LOGE("init_task", "Pairing failed: missing device info");
        vTaskDelete(NULL);
        return;
    }
    
    ESP_LOGI("init_task", "Pairing success. Device ID: %.20s", deviceID);

    // Step 2: MQTT Initialization - Use info from API response
    // Build MQTT topics using device_id from API
    char topic_pub[128], topic_sub[128];
    snprintf(topic_pub, sizeof(topic_pub), "/oneM2M/req/%s/in-cse/json", deviceID);
    snprintf(topic_sub, sizeof(topic_sub), "/oneM2M/resp/%s/in-cse/json", deviceID);

    my_mqtt_init_t config;
    memset(&config, 0, sizeof(config));
    
    // Copy values safely
    strncpy(config.server, "203.171.21.150", sizeof(config.server) - 1);
    config.port = 2007;
    strncpy(config.access_token, token ? token : "", sizeof(config.access_token) - 1);
    strncpy(config.device_id, deviceID ? deviceID : "", sizeof(config.device_id) - 1);
    strncpy(config.topic_pub, topic_pub, sizeof(config.topic_pub) - 1);
    strncpy(config.topic_sub, topic_sub, sizeof(config.topic_sub) - 1);
    
    ESP_LOGI("init_task", "Initializing MQTT...");
    ESP_LOGI("init_task", "  Server: %s:%d", config.server, config.port);
    ESP_LOGI("init_task", "  Device: %s", config.device_id);

    if (!is_wifi_connected) {
        ESP_LOGE("init_task", "WiFi not connected");
        vTaskDelete(NULL);
        return;
    }
    
    esp_err_t r = my_mqtt_init(&config);
    if (r != ESP_OK) {
        ESP_LOGE("init_task", "MQTT init failed: %s", esp_err_to_name(r));
        vTaskDelete(NULL);
        return;
    }
    
    ESP_LOGI("init_task", "MQTT initialized, waiting for connection...");
    
    // Wait for MQTT to connect (max 10 seconds)
    int mqtt_wait_count = 0;
    while (!my_mqtt_is_connected() && mqtt_wait_count < 20) {
        vTaskDelay(pdMS_TO_TICKS(500));
        mqtt_wait_count++;
    }
    
    if (!my_mqtt_is_connected()) {
        ESP_LOGE("init_task", "MQTT connection timeout");
        vTaskDelete(NULL);
        return;
    }
    
    ESP_LOGI("init_task", " MQTT connected successfully");

    // Step 3: Initialize OneIoT platform message builder
    ESP_LOGI("init_task", "Initializing PlatformMessenger...");

    // reset all sturctures and set device config
    PlatformMessenger_Init();

    // set device config for message builder
    PlatformMessenger_Set_Device_Config(
        deviceID,
        deviceName ? deviceName : "Device",
        token,
        "/in-cse",
        "/in-name"
    );
    
    extern ResourceNames resourceNames;
    
    strncpy(resourceNames.container.platform, "platform-cmd", sizeof(resourceNames.container.platform) - 1);
    strncpy(resourceNames.container.application, "application-cmd", sizeof(resourceNames.container.application) - 1);
    strncpy(resourceNames.container.telemetry, "telemetry", sizeof(resourceNames.container.telemetry) - 1);
    strncpy(resourceNames.subscription.platform, "platform-sub", sizeof(resourceNames.subscription.platform) - 1);
    strncpy(resourceNames.subscription.application, "application-sub", sizeof(resourceNames.subscription.application) - 1);
    
    // Step 4: Initialize OneIoT platform flow state machine
    ESP_LOGI("init_task", "Starting OneIoT platform flow...");
    vTaskDelay(pdMS_TO_TICKS(1000)); // Wait for MQTT connection to stabilize

    // Initialize platform flow (creates AE, containers, subscriptions in sequence)
    oneiot_platform_init();
    
    // Step 5: Process OneIoT flow continuously until ready
    unsigned long last_process_time = 0;
    const unsigned long PROCESS_INTERVAL_MS = 500; // Process every 500ms
    int process_count = 0;
    
    ESP_LOGI("init_task", "Processing OneIoT flow..."); 
    while (1) {
        unsigned long current_time = xTaskGetTickCount();
        
        // Process platform flow
        if ((current_time - last_process_time) * portTICK_PERIOD_MS >= PROCESS_INTERVAL_MS) {
            int res = oneiot_platform_process();
            ESP_LOGI("[init_task]", "OneIoT process result: %d", res);
            last_process_time = current_time;
            
            if (process_count++ % 10 == 0) {
                ESP_LOGI("[init_task]", "OneIoT processing... (loop %d)", process_count);
            }
            
            if (oneiot_is_ready()) {
                ESP_LOGI("[init_task]", "OneIoT platform ready!");
                break;
            }
        }
        
        vTaskDelay(pdMS_TO_TICKS(100));
        
        // Timeout after 60 seconds
        if (xTaskGetTickCount() * portTICK_PERIOD_MS > 60000) {
            ESP_LOGW("[init_task]", "OneIoT setup timeout");
            break;
        }
    }
    
    // Create telemetry task once ready
    ESP_LOGI("[init_task]", "Creating telemetry task...");
    xTaskCreate(telemetry_task, "telemetry_task", 8192, NULL, 4, NULL);
    
    // Clean up this task
    ESP_LOGI("[init_task]", "Deleting initialization task");
    vTaskDelete(NULL);
}


void telemetry_task(void *param)
{
    unsigned long last_telemetry_time = 0;
    const unsigned long TELEMETRY_INTERVAL_MS = 10000; // Send every 10 seconds
    
    while (1) {
        unsigned long current_time = xTaskGetTickCount();
        
        if ((current_time - last_telemetry_time) * portTICK_PERIOD_MS >= TELEMETRY_INTERVAL_MS) {
    
            
            
            last_telemetry_time = current_time;
        }
        
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

void pair_payment_speaker_task(void *param)
{
    const char *sn = (const char *)param;
    pair_payment_speaker(sn);
    vTaskDelete(NULL);
}

