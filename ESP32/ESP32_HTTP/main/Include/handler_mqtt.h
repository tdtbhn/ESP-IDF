#ifndef __HANDELER_MQTT__
#define __HANDELER_MQTT__


#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "error_code.h"

#define MAX_STRING_LENGTH 256
#define MAX_JSON_PAYLOAD 2048
    /**
     * @brief Structure to hold decoded response from platform
     * Used for responses to CREATE/UPDATE/DELETE/RETRIEVE operations
     */
    typedef struct
    {
        int rsc;                             // Response status code (2xxx = success, 4xxx/5xxx = error)
        char rqi[MAX_STRING_LENGTH];         // Request identifier (to match with request)
        char fr[MAX_STRING_LENGTH];          // From (sender ID)
        char to[MAX_STRING_LENGTH];          // To (receiver ID)
        char resourceUri[MAX_STRING_LENGTH]; // Resource URI from response
        char aeid[MAX_STRING_LENGTH];        // AE-ID (extracted from response if available)
        char resourceId[MAX_STRING_LENGTH];  // Resource ID (extracted from URI)
        bool isSuccess;                      // Quick check: true if rsc is 2xxx
        char errorMsg[MAX_STRING_LENGTH];    // Error message if failed
    } DecodedResponse;

    /**
     * @brief Structure to hold decoded notification from platform
     * Used when platform sends notifications (subscriptions triggered)
     */
    typedef struct
    {
        int op;                             // Operation type (5 = NOTIFY)
        char rqi[MAX_STRING_LENGTH];        // Request identifier
        char fr[MAX_STRING_LENGTH];         // From (notification source)
        char to[MAX_STRING_LENGTH];         // To (notification destination)
        int net;                            // Notification event type
        char sur[MAX_STRING_LENGTH];        // Subscription reference (which subscription triggered this)
        char contentData[MAX_JSON_PAYLOAD]; // Content data (con field - actual data)
        char resourceId[MAX_STRING_LENGTH]; // Resource ID that triggered notification
        int resourceType;                   // Resource type (ty)
        bool isValid;                       // Whether notification structure is valid
        char errorMsg[MAX_STRING_LENGTH];   // Error message if invalid
    } DecodedNotification;

    /**
     * @brief Initialize DecodedResponse structure
     * @param response Pointer to DecodedResponse structure
     */
    void DecodedResponse_Init(DecodedResponse *response);

    /**
     * @brief Initialize DecodedNotification structure
     * @param notification Pointer to DecodedNotification structure
     */
    void DecodedNotification_Init(DecodedNotification *notification);

    /**
     * @brief Decode response message from platform
     * @details Parses JSON response for CREATE/UPDATE/DELETE/RETRIEVE operations
     * @param jsonPayload Raw JSON string from MQTT
     * @param response Pointer to DecodedResponse structure to fill
     * @return 0 on success, negative error code on failure
     */
    int MQTTMessageHandler_Decode_Response(const char *jsonPayload, DecodedResponse *response);

    /**
     * @brief Decode notification message from platform
     * @details Parses JSON notification sent via subscription
     * @param jsonPayload Raw JSON string from MQTT
     * @param notification Pointer to DecodedNotification structure to fill
     * @return 0 on success, negative error code on failure
     */
    int MQTTMessageHandler_Decode_Notification(const char *jsonPayload, DecodedNotification *notification);

    // ==================== HELPER FUNCTIONS ====================

    /**
     * @brief Check if response status code indicates success
     * @param rsc Response status code
     * @return true if 2xxx (success), false otherwise
     */
    bool MQTTMessageHandler_Is_Success_Response(int rsc);

    /**
     * @brief Extract AE-ID from decoded response
     * @param response Pointer to DecodedResponse structure
     * @param output Buffer to store extracted AEID
     * @param output_size Size of output buffer
     * @return 0 on success, negative error code on failure
     */
    int MQTTMessageHandler_Extract_AEID(const DecodedResponse *response, char *output, size_t output_size);

    /**
     * @brief Extract Resource ID from decoded response
     * @param response Pointer to DecodedResponse structure
     * @param output Buffer to store extracted Resource ID
     * @param output_size Size of output buffer
     * @return 0 on success, negative error code on failure
     */
    int MQTTMessageHandler_Extract_Resource_ID(const DecodedResponse *response, char *output, size_t output_size);

    /**
     * @brief Extract command data from notification content
     * @param notification Pointer to DecodedNotification structure
     * @param output Buffer to store extracted command data
     * @param output_size Size of output buffer
     * @return 0 on success, negative error code on failure
     */
    int MQTTMessageHandler_Extract_Command_Data(const DecodedNotification *notification, char *output, size_t output_size);

    /**
     * @brief Print decoded response for debugging
     * @param response Pointer to DecodedResponse to print
     * @param print_func Function pointer for printing (e.g., printf, Serial.println wrapper)
     */
    void MQTTMessageHandler_Print_Decoded_Response(const DecodedResponse *response, void (*print_func)(const char *));

    /**
     * @brief Print decoded notification for debugging
     * @param notification Pointer to DecodedNotification to print
     * @param print_func Function pointer for printing (e.g., printf, Serial.println wrapper)
     */
    void MQTTMessageHandler_Print_Decoded_Notification(const DecodedNotification *notification, void (*print_func)(const char *));


#endif // __HANDELER_MQTT__