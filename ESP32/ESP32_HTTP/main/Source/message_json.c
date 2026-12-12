#include "message_json.h"
#include "cJSON.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>

/*
 * This implementation uses cJSON library for robust JSON handling.
 * cJSON is included in thirdparty/cjson/ directory.
 */

// Global instances
DeviceConfig deviceConfig = {0};
RequestIdentifiers requestIds = {0};
ResourceNames resourceNames = {0};

// Static counter for request ID generation
static uint32_t request_counter = 0;

/**
 * @brief Initialize the platform messenger
 */
void PlatformMessenger_Init(void)
{
    memset(&deviceConfig, 0, sizeof(DeviceConfig));
    memset(&requestIds, 0, sizeof(RequestIdentifiers));
    memset(&resourceNames, 0, sizeof(ResourceNames));
    request_counter = 0;
}

/**
 * @brief Helper function to convert cJSON object to string and copy to buffer
 */
static int json_to_string(cJSON *json, char *output, size_t output_size)
{
    if (!json || !output || output_size == 0)
    {
        return ERROR_INVALID_RESPONSE;
    }

    char *json_str = cJSON_PrintUnformatted(json);
    if (!json_str)
    {
        return ERROR_JSON_SERIALIZE_FAILED;
    }

    size_t len = strlen(json_str);
    if (len >= output_size)
    {
        cJSON_free(json_str);
        return ERROR_JSON_SERIALIZE_FAILED;
    }

    strcpy(output, json_str);
    cJSON_free(json_str);

    return 0;
}

/**
 * @brief Generate unique request identifier
 */
int PlatformMessenger_Generate_Request_ID(const char *prefix, char *output, size_t output_size)
{
    if (!prefix || !output || output_size == 0)
    {
        return ERROR_INVALID_RESPONSE;
    }

    request_counter++;
    uint32_t timestamp = Platform_Get_Millis();

    int result = snprintf(output, output_size, "%s_%lu_%lu",
                          prefix, (unsigned long)timestamp, (unsigned long)request_counter);

    if (result < 0 || (size_t)result >= output_size)
    {
        return ERROR_JSON_SERIALIZE_FAILED;
    }

    return 0;
}

/**
 * @brief Set device configuration parameters
 */
void PlatformMessenger_Set_Device_Config(const char *deviceId, const char *deviceName,
                                         const char *accessToken, const char *cseId,
                                         const char *cseName)
{
    if (deviceId)
        strncpy(deviceConfig.device_ID, deviceId, MAX_STRING_LENGTH - 1);
    if (deviceName)
        strncpy(deviceConfig.device_Name, deviceName, MAX_STRING_LENGTH - 1);
    if (accessToken)
        strncpy(deviceConfig.device_Token, accessToken, MAX_STRING_LENGTH - 1);
    if (cseId)
        strncpy(deviceConfig.cse_id_info, cseId, MAX_STRING_LENGTH - 1);
    if (cseName)
        strncpy(deviceConfig.cse_name_info, cseName, MAX_STRING_LENGTH - 1);
}

/**
 * @brief Update AEID after receiving from platform
 */
void PlatformMessenger_Update_AEID(const char *aeid)
{
    if (aeid)
    {
        strncpy(deviceConfig.aeid_info, aeid, MAX_STRING_LENGTH - 1);
        deviceConfig.aeid_info[MAX_STRING_LENGTH - 1] = '\0';
    }
}

/**
 * @brief Create JSON payload for registering AE-ID using cJSON
 */
int PlatformMessenger_Request_Create_AEID(char *output, size_t output_size)
{
    if (!output || output_size == 0)
    {
        return ERROR_INVALID_RESPONSE;
    }

    // Build MQTT address
    char mqtt_addr[MAX_PATH_LENGTH];
    snprintf(mqtt_addr, sizeof(mqtt_addr), "mqtt://%s", deviceConfig.device_ID);

    // Build CSE address
    char cse_addr[MAX_PATH_LENGTH];
    snprintf(cse_addr, sizeof(cse_addr), "%s%s",
             deviceConfig.cse_id_info, deviceConfig.cse_name_info);

    // Create JSON using cJSON
    cJSON *root = cJSON_CreateObject();
    if (!root)
        return ERROR_JSON_SERIALIZE_FAILED;

    cJSON_AddStringToObject(root, "fr", deviceConfig.device_ID);
    cJSON_AddNumberToObject(root, "op", OP_CREATE);

    // Add pc object
    cJSON *pc = cJSON_CreateObject();
    cJSON *m2m_ae = cJSON_CreateObject();

    cJSON_AddStringToObject(m2m_ae, "api", API_NAME);
    cJSON_AddBoolToObject(m2m_ae, "rr", true);

    cJSON *poa = cJSON_CreateArray();
    cJSON_AddItemToArray(poa, cJSON_CreateString(mqtt_addr));
    cJSON_AddItemToObject(m2m_ae, "poa", poa);

    cJSON_AddStringToObject(m2m_ae, "rn", deviceConfig.device_Name);

    cJSON *srv = cJSON_CreateArray();
    cJSON_AddItemToArray(srv, cJSON_CreateString("3"));
    cJSON_AddItemToObject(m2m_ae, "srv", srv);

    cJSON_AddItemToObject(pc, "m2m:ae", m2m_ae);
    cJSON_AddItemToObject(root, "pc", pc);

    cJSON_AddStringToObject(root, "rqi", requestIds.aeid);
    cJSON_AddStringToObject(root, "to", cse_addr);
    cJSON_AddNumberToObject(root, "ty", TY_AE);

    cJSON *tkns = cJSON_CreateArray();
    cJSON_AddItemToArray(tkns, cJSON_CreateString(deviceConfig.device_Token));
    cJSON_AddItemToObject(root, "tkns", tkns);

    int result = json_to_string(root, output, output_size);
    cJSON_Delete(root);

    return result;
}

/**
 * @brief Create payload to RETRIEVE previously registered AE-ID information using cJSON
 */
int PlatformMessenger_Request_Retrieve_AEID(char *output, size_t output_size)
{
    if (!output || output_size == 0)
    {
        return ERROR_INVALID_RESPONSE;
    }

    // Build full path to AE resource
    char ae_path[MAX_PATH_LENGTH];
    snprintf(ae_path, sizeof(ae_path), "%s%s/%s",
             deviceConfig.cse_id_info,
             deviceConfig.cse_name_info,
             deviceConfig.device_Name);

    // Create JSON using cJSON
    cJSON *root = cJSON_CreateObject();
    if (!root)
        return ERROR_JSON_SERIALIZE_FAILED;

    cJSON_AddStringToObject(root, "fr", deviceConfig.device_ID);
    cJSON_AddNumberToObject(root, "op", OP_RETRIEVE);
    cJSON_AddStringToObject(root, "rqi", requestIds.aeid);
    cJSON_AddStringToObject(root, "to", ae_path);
    cJSON_AddNumberToObject(root, "ty", TY_AE);

    cJSON *tkns = cJSON_CreateArray();
    cJSON_AddItemToArray(tkns, cJSON_CreateString(deviceConfig.device_Token));
    cJSON_AddItemToObject(root, "tkns", tkns);

    int result = json_to_string(root, output, output_size);
    cJSON_Delete(root);

    return result;
}

/**
 * @brief Create container to hold platform commands using cJSON
 */
int PlatformMessenger_Request_Create_Container_Platform(char *output, size_t output_size)
{
    if (!output || output_size == 0)
    {
        return ERROR_INVALID_RESPONSE;
    }

    // Build parent path
    char parent_path[MAX_PATH_LENGTH];
    snprintf(parent_path, sizeof(parent_path), "%s%s/%s",
             deviceConfig.cse_id_info,
             deviceConfig.cse_name_info,
             deviceConfig.device_Name);

    // Create JSON using cJSON
    cJSON *root = cJSON_CreateObject();
    if (!root)
        return ERROR_JSON_SERIALIZE_FAILED;

    cJSON_AddStringToObject(root, "fr", deviceConfig.aeid_info);
    cJSON_AddNumberToObject(root, "op", OP_CREATE);

    cJSON *pc = cJSON_CreateObject();
    cJSON *m2m_cnt = cJSON_CreateObject();
    cJSON_AddStringToObject(m2m_cnt, "rn", resourceNames.container.platform);
    cJSON_AddItemToObject(pc, "m2m:cnt", m2m_cnt);
    cJSON_AddItemToObject(root, "pc", pc);

    cJSON_AddStringToObject(root, "rqi", requestIds.container.platform);
    cJSON_AddStringToObject(root, "to", parent_path);
    cJSON_AddNumberToObject(root, "ty", TY_CONTAINER);

    cJSON *tkns = cJSON_CreateArray();
    cJSON_AddItemToArray(tkns, cJSON_CreateString(deviceConfig.device_Token));
    cJSON_AddItemToObject(root, "tkns", tkns);

    int result = json_to_string(root, output, output_size);
    cJSON_Delete(root);

    return result;
}

/**
 * @brief Create subscription to receive notifications for platform commands using cJSON
 */
int PlatformMessenger_Request_Create_Subscription_Platform(char *output, size_t output_size)
{
    if (!output || output_size == 0)
    {
        return ERROR_INVALID_RESPONSE;
    }

    // Build notification URI
    char notif_uri[MAX_PATH_LENGTH];
    snprintf(notif_uri, sizeof(notif_uri), "%s/%s",
             deviceConfig.cse_id_info, deviceConfig.aeid_info);

    // Build container path
    char container_path[MAX_PATH_LENGTH];
    snprintf(container_path, sizeof(container_path), "%s%s/%s/%s",
             deviceConfig.cse_id_info,
             deviceConfig.cse_name_info,
             deviceConfig.device_Name,
             resourceNames.container.platform);

    // Create JSON using cJSON
    cJSON *root = cJSON_CreateObject();
    if (!root)
        return ERROR_JSON_SERIALIZE_FAILED;

    cJSON_AddStringToObject(root, "fr", deviceConfig.aeid_info);
    cJSON_AddNumberToObject(root, "op", OP_CREATE);

    cJSON *pc = cJSON_CreateObject();
    cJSON *m2m_sub = cJSON_CreateObject();
    cJSON_AddStringToObject(m2m_sub, "rn", resourceNames.subscription.platform);

    cJSON *enc = cJSON_CreateObject();
    cJSON *net = cJSON_CreateArray();
    cJSON_AddItemToArray(net, cJSON_CreateNumber(NET_CREATE_DIRECT_CHILD));
    cJSON_AddItemToObject(enc, "net", net);
    cJSON_AddItemToObject(m2m_sub, "enc", enc);

    cJSON *nu = cJSON_CreateArray();
    cJSON_AddItemToArray(nu, cJSON_CreateString(notif_uri));
    cJSON_AddItemToObject(m2m_sub, "nu", nu);

    cJSON_AddNumberToObject(m2m_sub, "nct", 1);

    cJSON_AddItemToObject(pc, "m2m:sub", m2m_sub);
    cJSON_AddItemToObject(root, "pc", pc);

    cJSON_AddStringToObject(root, "rqi", requestIds.subscription.platform);
    cJSON_AddStringToObject(root, "to", container_path);
    cJSON_AddNumberToObject(root, "ty", TY_SUBSCRIPTION);

    cJSON *tkns = cJSON_CreateArray();
    cJSON_AddItemToArray(tkns, cJSON_CreateString(deviceConfig.device_Token));
    cJSON_AddItemToObject(root, "tkns", tkns);

    int result = json_to_string(root, output, output_size);
    cJSON_Delete(root);

    return result;
}

/**
 * @brief Create container to hold application commands using cJSON
 */
int PlatformMessenger_Request_Create_Container_Application(char *output, size_t output_size)
{
    if (!output || output_size == 0)
    {
        return ERROR_INVALID_RESPONSE;
    }

    // Build parent path
    char parent_path[MAX_PATH_LENGTH];
    snprintf(parent_path, sizeof(parent_path), "%s%s/%s",
             deviceConfig.cse_id_info,
             deviceConfig.cse_name_info,
             deviceConfig.device_Name);

    // Create JSON using cJSON
    cJSON *root = cJSON_CreateObject();
    if (!root)
        return ERROR_JSON_SERIALIZE_FAILED;

    cJSON_AddStringToObject(root, "fr", deviceConfig.aeid_info);
    cJSON_AddNumberToObject(root, "op", OP_CREATE);

    cJSON *pc = cJSON_CreateObject();
    cJSON *m2m_cnt = cJSON_CreateObject();
    cJSON_AddStringToObject(m2m_cnt, "rn", resourceNames.container.application);
    cJSON_AddItemToObject(pc, "m2m:cnt", m2m_cnt);
    cJSON_AddItemToObject(root, "pc", pc);

    cJSON_AddStringToObject(root, "rqi", requestIds.container.application);
    cJSON_AddStringToObject(root, "to", parent_path);
    cJSON_AddNumberToObject(root, "ty", TY_CONTAINER);

    cJSON *tkns = cJSON_CreateArray();
    cJSON_AddItemToArray(tkns, cJSON_CreateString(deviceConfig.device_Token));
    cJSON_AddItemToObject(root, "tkns", tkns);

    int result = json_to_string(root, output, output_size);
    cJSON_Delete(root);

    return result;
}

/**
 * @brief Create subscription to receive notifications for application commands using cJSON
 */
int PlatformMessenger_Request_Create_Subscription_Application(char *output, size_t output_size)
{
    if (!output || output_size == 0)
    {
        return ERROR_INVALID_RESPONSE;
    }

    // Build notification URI
    char notif_uri[MAX_PATH_LENGTH];
    snprintf(notif_uri, sizeof(notif_uri), "%s/%s",
             deviceConfig.cse_id_info, deviceConfig.aeid_info);

    // Build container path
    char container_path[MAX_PATH_LENGTH];
    snprintf(container_path, sizeof(container_path), "%s%s/%s/%s",
             deviceConfig.cse_id_info,
             deviceConfig.cse_name_info,
             deviceConfig.device_Name,
             resourceNames.container.application);

    // Create JSON using cJSON
    cJSON *root = cJSON_CreateObject();
    if (!root)
        return ERROR_JSON_SERIALIZE_FAILED;

    cJSON_AddStringToObject(root, "fr", deviceConfig.aeid_info);
    cJSON_AddNumberToObject(root, "op", OP_CREATE);

    cJSON *pc = cJSON_CreateObject();
    cJSON *m2m_sub = cJSON_CreateObject();
    cJSON_AddStringToObject(m2m_sub, "rn", resourceNames.subscription.application);

    cJSON *enc = cJSON_CreateObject();
    cJSON *net = cJSON_CreateArray();
    cJSON_AddItemToArray(net, cJSON_CreateNumber(NET_CREATE_DIRECT_CHILD));
    cJSON_AddItemToObject(enc, "net", net);
    cJSON_AddItemToObject(m2m_sub, "enc", enc);

    cJSON *nu = cJSON_CreateArray();
    cJSON_AddItemToArray(nu, cJSON_CreateString(notif_uri));
    cJSON_AddItemToObject(m2m_sub, "nu", nu);

    cJSON_AddNumberToObject(m2m_sub, "nct", 1);

    cJSON_AddItemToObject(pc, "m2m:sub", m2m_sub);
    cJSON_AddItemToObject(root, "pc", pc);

    cJSON_AddStringToObject(root, "rqi", requestIds.subscription.application);
    cJSON_AddStringToObject(root, "to", container_path);
    cJSON_AddNumberToObject(root, "ty", TY_SUBSCRIPTION);

    cJSON *tkns = cJSON_CreateArray();
    cJSON_AddItemToArray(tkns, cJSON_CreateString(deviceConfig.device_Token));
    cJSON_AddItemToObject(root, "tkns", tkns);

    int result = json_to_string(root, output, output_size);
    cJSON_Delete(root);

    return result;
}

/**
 * @brief Send telemetry data from device to APP using cJSON
 */
int PlatformMessenger_Send_Content_Instance_Telemetry(const char *strContent, const char *rqi,
                                                      char *output, size_t output_size)
{
    if (!output || output_size == 0 || !strContent)
    {
        return ERROR_INVALID_RESPONSE;
    }

    // Use provided RQI or default
    const char *request_id = (rqi && strlen(rqi) > 0) ? rqi : requestIds.container.application;

    // Build container path
    char container_path[MAX_PATH_LENGTH];
    snprintf(container_path, sizeof(container_path), "%s%s/%s/%s",
             deviceConfig.cse_id_info,
             deviceConfig.cse_name_info,
             deviceConfig.device_Name,
             resourceNames.container.application);

    // Create JSON using cJSON
    cJSON *root = cJSON_CreateObject();
    if (!root)
        return ERROR_JSON_SERIALIZE_FAILED;

    cJSON_AddStringToObject(root, "fr", deviceConfig.aeid_info);
    cJSON_AddNumberToObject(root, "op", OP_CREATE);

    cJSON *pc = cJSON_CreateObject();
    cJSON *m2m_cin = cJSON_CreateObject();
    cJSON_AddStringToObject(m2m_cin, "cnf", "application/json:0");
    cJSON_AddStringToObject(m2m_cin, "con", strContent);
    cJSON_AddItemToObject(pc, "m2m:cin", m2m_cin);
    cJSON_AddItemToObject(root, "pc", pc);

    cJSON_AddStringToObject(root, "rqi", request_id);
    cJSON_AddStringToObject(root, "to", container_path);
    cJSON_AddNumberToObject(root, "ty", TY_CONTENT_INSTANCE);

    cJSON *tkns = cJSON_CreateArray();
    cJSON_AddItemToArray(tkns, cJSON_CreateString(deviceConfig.device_Token));
    cJSON_AddItemToObject(root, "tkns", tkns);

    int result = json_to_string(root, output, output_size);
    cJSON_Delete(root);

    return result;
}

/**
 * @brief Send command response from device to app
 */
int PlatformMessenger_Send_Content_Instance_Command(const char *strContent,
                                                    char *output, size_t output_size)
{
    // Same as telemetry, uses application container
    return PlatformMessenger_Send_Content_Instance_Telemetry(strContent, NULL, output, output_size);
}

/**
 * @brief Send "CONNECTED" status to app using cJSON
 */
int PlatformMessenger_Send_Status_Connected(char *output, size_t output_size)
{
    if (!output || output_size == 0)
    {
        return ERROR_INVALID_RESPONSE;
    }

    // Create status content as JSON string
    uint32_t timestamp = Platform_Get_Millis();
    char status_content[256];
    snprintf(status_content, sizeof(status_content),
             "{\"status\":\"connected\",\"timestamp\":%lu}",
             (unsigned long)timestamp);

    return PlatformMessenger_Send_Content_Instance_Telemetry(status_content, NULL, output, output_size);
}

/**
 * @brief Create response to send back to platform using cJSON
 */
int PlatformMessenger_Send_Response_To_Platform(const char *str_rqi,
                                                char *output, size_t output_size)
{
    if (!output || output_size == 0 || !str_rqi)
    {
        return ERROR_INVALID_RESPONSE;
    }

    // Create JSON using cJSON
    cJSON *root = cJSON_CreateObject();
    if (!root)
        return ERROR_JSON_SERIALIZE_FAILED;

    cJSON_AddStringToObject(root, "fr", deviceConfig.aeid_info);
    cJSON_AddNumberToObject(root, "op", OP_DELETE);
    cJSON_AddStringToObject(root, "rqi", str_rqi);
    cJSON_AddNumberToObject(root, "rsc", RSC_OK);

    int result = json_to_string(root, output, output_size);
    cJSON_Delete(root);

    return result;
}
