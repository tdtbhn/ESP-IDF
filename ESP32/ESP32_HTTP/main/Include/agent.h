#ifndef __AGENT__
#define __AGENT__

#include <esp_http_server.h>
#include <esp_http_client.h>
#include <esp_crt_bundle.h>
#include "esp_err.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "cJSON.h"

#define MAX_HTTP_OUTPUT_BUFFER 2048
#define URL "https://api-oneretail-dev.vnpt-technology.vn/api/virtual-devices/device-request?uid="

extern int is_wifi_connected; // set when wifi or 4G is connected
extern char *deviceName;
extern char *deviceID;
extern char *token;
extern char *appNameGlobal;

typedef enum {
    STATE_IDLE = 0,
    STATE_CREATING_AE,
    STATE_WAITING_AE,
    STATE_RETRIEVING_AE,
    STATE_WAITING_AE_RETRIEVE,
    STATE_CREATING_CNT_PLATFORM,
    STATE_WAITING_CNT_PLATFORM,
    STATE_CREATING_CNT_APPLICATION,
    STATE_WAITING_CNT_APPLICATION,
    STATE_CREATING_SUB_PLATFORM,
    STATE_WAITING_SUB_PLATFORM,
    STATE_CREATING_SUB_APPLICATION,
    STATE_WAITING_SUB_APPLICATION,
    STATE_READY
} OneIoT_State_t;

typedef struct {
    OneIoT_State_t current_state;
    char aeid[256];
    unsigned long last_request_time;
    int retry_count;
    bool received_response;
} OneIoT_FlowContext_t;

#define MQTT_TOPIC_MAX_LEN 320  // Increased to handle long AEID

/**
 * @brief function to pair payment speaker with backend using device SN
 * 
 * @param Sn_device 
 */
void pair_payment_speaker(const char *Sn_device);

/**
 * @brief function to send HTTP request to backend API to get device info using SN, and parse JSON response
 * 
 * @param url 
 * @param device_sn 
 * @param response_buffer 
 * @return esp_err_t 
 */
esp_err_t http_request_device_info(const char *url, const char *device_sn, char **response_buffer);

/**
 * @brief function to parse JSON response from API and extract device info (deviceName, deviceID, token, appName)
 * 
 * @param json_str 
 * @return esp_err_t 
 */
esp_err_t parse_device_info_json(const char *json_str);

/**
 * @brief Initialize OneIoT platform setup (called after MQTT connection)
 */
void oneiot_platform_init(void);

/**
 * @brief Process OneIoT platform flow (should be called periodically)
 * Handles state machine for: AE creation → Container creation → Subscription → Ready
 */
int oneiot_platform_process(void);




typedef struct 
{
    char device_id[50];
    char device_name[50];
}connected_inf;
/**
 * @brief function status from device to backend (connected)
 * 
 */
void send_status_connected(void);


/**
 * @brief Check if OneIoT platform is ready (all setup complete)
 * @return true if ready to send telemetry
 */
bool oneiot_is_ready(void);

#endif // __AGENT__