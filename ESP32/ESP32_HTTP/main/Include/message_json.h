#ifndef __MESSAGE_JSON__
#define __MESSAGE_JSON__

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "error_code.h"

// ==================== Application Configuration ====================
#define API_NAME "vn.vnpttech.agritech" // Default Application ID for oneM2M
#define JSON_BUFFER_SIZE 2048
#define MAX_STRING_LENGTH 256
#define MAX_PATH_LENGTH 2048

/**
 * @brief Structure to hold request identifiers (rqi)
 * Used for tracking request-response pairs
 */
typedef struct
{
    char aeid[MAX_STRING_LENGTH];

    struct
    {
        char application[MAX_STRING_LENGTH];
        char platform[MAX_STRING_LENGTH];
        char telemetry[MAX_STRING_LENGTH];
    } container;

    struct
    {
        char application[MAX_STRING_LENGTH];
        char platform[MAX_STRING_LENGTH];
    } subscription;

    char contentInstance[MAX_STRING_LENGTH];
    char deviceStatus[MAX_STRING_LENGTH];
} RequestIdentifiers;

/**
 * @brief Structure to hold resource names (rn)
 * Used for naming resources when creating them
 */
typedef struct
{
    struct
    {
        char application[MAX_STRING_LENGTH];
        char platform[MAX_STRING_LENGTH];
        char telemetry[MAX_STRING_LENGTH];
        char status[MAX_STRING_LENGTH];
    } container;

    struct
    {
        char application[MAX_STRING_LENGTH];
        char platform[MAX_STRING_LENGTH];
    } subscription;
} ResourceNames;

/**
 * @brief Device configuration structure
 * Contains all device-specific settings and identifiers
 */
typedef struct
{
    char device_ID[MAX_STRING_LENGTH];
    char device_Name[MAX_STRING_LENGTH];
    char device_Token[MAX_STRING_LENGTH];
    char cse_id_info[MAX_STRING_LENGTH];
    char cse_name_info[MAX_STRING_LENGTH];
    char aeid_info[MAX_STRING_LENGTH];
} DeviceConfig;

extern RequestIdentifiers requestIds;
extern ResourceNames resourceNames;
extern DeviceConfig deviceConfig;

/**
 * @brief Initialize the platform messenger
 */
void PlatformMessenger_Init(void);

/**
 * @brief Create JSON payload for registering AE-ID (Application Entity ID) with platform
 * @param output Buffer to store the generated JSON payload
 * @param output_size Size of the output buffer
 * @return 0 on success, negative error code on failure
 */
int PlatformMessenger_Request_Create_AEID(char *output, size_t output_size);

/**
 * @brief Create payload to RETRIEVE previously registered AE-ID information
 * @param output Buffer to store the generated JSON payload
 * @param output_size Size of the output buffer
 * @return 0 on success, negative error code on failure
 */
int PlatformMessenger_Request_Retrieve_AEID(char *output, size_t output_size);

/**
 * @brief Create container to hold platform commands
 * @param output Buffer to store the generated JSON payload
 * @param output_size Size of the output buffer
 * @return 0 on success, negative error code on failure
 */
int PlatformMessenger_Request_Create_Container_Platform(char *output, size_t output_size);

/**
 * @brief Create subscription to receive notifications when there's new platform command
 * @param output Buffer to store the generated JSON payload
 * @param output_size Size of the output buffer
 * @return 0 on success, negative error code on failure
 */
int PlatformMessenger_Request_Create_Subscription_Platform(char *output, size_t output_size);

/**
 * @brief Create container to hold application commands
 * @param output Buffer to store the generated JSON payload
 * @param output_size Size of the output buffer
 * @return 0 on success, negative error code on failure
 */
int PlatformMessenger_Request_Create_Container_Application(char *output, size_t output_size);

/**
 * @brief Create subscription to receive notifications when there's new application command
 * @param output Buffer to store the generated JSON payload
 * @param output_size Size of the output buffer
 * @return 0 on success, negative error code on failure
 */
int PlatformMessenger_Request_Create_Subscription_Application(char *output, size_t output_size);

/**
 * @brief Send telemetry data from device to APP (via application container)
 * @param strContent JSON string containing telemetry data
 * @param rqi Request identifier for tracking (optional, use NULL for default)
 * @param output Buffer to store the generated JSON payload
 * @param output_size Size of the output buffer
 * @return 0 on success, negative error code on failure
 */
int PlatformMessenger_Send_Content_Instance_Telemetry(const char *strContent, const char *rqi,
                                                        char *output, size_t output_size);

/**
 * @brief Send command response from device to app
 * @param strContent JSON string containing command processing result
 * @param output Buffer to store the generated JSON payload
 * @param output_size Size of the output buffer
 * @return 0 on success, negative error code on failure
 */
int PlatformMessenger_Send_Content_Instance_Command(const char *strContent,
                                                    char *output, size_t output_size);

/**
 * @brief Send "CONNECTED" status to app
 * @param output Buffer to store the generated JSON payload
 * @param output_size Size of the output buffer
 * @return 0 on success, negative error code on failure
 */
int PlatformMessenger_Send_Status_Connected(char *output, size_t output_size);

/**
 * @brief Create response to send back to platform
 * @param str_rqi Request Identifier of the request to respond to
 * @param output Buffer to store the generated JSON payload
 * @param output_size Size of the output buffer
 * @return 0 on success, negative error code on failure
 */
int PlatformMessenger_Send_Response_To_Platform(const char *str_rqi,
                                                char *output, size_t output_size);

// ==================== UTILITY FUNCTIONS ====================

/**
 * @brief Generate unique request identifier
 * @param prefix Prefix for the request ID (e.g., "req_aeid", "req_cnt")
 * @param output Buffer to store the generated request ID
 * @param output_size Size of the output buffer
 * @return 0 on success, negative error code on failure
 */
int PlatformMessenger_Generate_Request_ID(const char *prefix, char *output, size_t output_size);

/**
 * @brief Set device configuration parameters
 * @param deviceId Device ID
 * @param deviceName Device name
 * @param accessToken Access token for authentication
 * @param cseId CSE ID
 * @param cseName CSE name
 */
void PlatformMessenger_Set_Device_Config(const char *deviceId, const char *deviceName,
                                            const char *accessToken, const char *cseId,
                                            const char *cseName);

/**
 * @brief Update AEID after receiving from platform
 * @param aeid The AEID received from platform
 */
void PlatformMessenger_Update_AEID(const char *aeid);

/**
 * @brief Get current timestamp in milliseconds
 * This function should be implemented by the platform-specific code
 * @return Current timestamp in milliseconds
 */
uint32_t Platform_Get_Millis(void);


#endif // __MESSAGE_JSON__