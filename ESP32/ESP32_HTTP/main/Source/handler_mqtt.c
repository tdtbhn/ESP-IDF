#include "handler_mqtt.h"
#include "cJSON.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

/*
 * This implementation uses cJSON library for robust JSON parsing.
 * cJSON is included in thirdparty/cjson/ directory.
 */

/********************************************************************************
 * PRIVATE HELPER FUNCTIONS
 ********************************************************************************/

/**
 * @brief Extract the last segment of URI as resource ID
 * @example "//in-cse/in-name/AE-TEST/cnt-platform" -> "cnt-platform"
 */
static void Extract_Resource_ID_From_URI(const char *uri, char *output, size_t output_size)
{
    if (!uri || !output || output_size == 0)
        return;

    // Find last '/' character
    const char *last_slash = strrchr(uri, '/');
    if (last_slash && *(last_slash + 1) != '\0')
    {
        strncpy(output, last_slash + 1, output_size - 1);
        output[output_size - 1] = '\0';
    }
    else
    {
        strncpy(output, uri, output_size - 1);
        output[output_size - 1] = '\0';
    }
}

/**
 * @brief Safe string copy from cJSON item
 */
static void safe_cjson_string_copy(cJSON *item, char *dest, size_t dest_size)
{
    if (!item || !cJSON_IsString(item) || !dest || dest_size == 0)
        return;

    const char *str = cJSON_GetStringValue(item);
    if (str)
    {
        strncpy(dest, str, dest_size - 1);
        dest[dest_size - 1] = '\0';
    }
}

/********************************************************************************
 * INITIALIZATION FUNCTIONS
 ********************************************************************************/

void DecodedResponse_Init(DecodedResponse *response)
{
    if (!response)
        return;

    memset(response, 0, sizeof(DecodedResponse));
    response->rsc = 0;
    response->isSuccess = false;
}

void DecodedNotification_Init(DecodedNotification *notification)
{
    if (!notification)
        return;

    memset(notification, 0, sizeof(DecodedNotification));
    notification->op = 0;
    notification->net = 0;
    notification->resourceType = 0;
    notification->isValid = false;
}

/********************************************************************************
 * MAIN DECODE FUNCTIONS
 ********************************************************************************/

/**
 * @brief Decode response from platform using cJSON
 */
int MQTTMessageHandler_Decode_Response(const char *jsonPayload, DecodedResponse *response)
{
    if (!jsonPayload || !response)
    {
        return ERROR_INVALID_RESPONSE;
    }

    DecodedResponse_Init(response);

    // Parse JSON
    cJSON *root = cJSON_Parse(jsonPayload);
    if (!root)
    {
        strncpy(response->errorMsg, "JSON parse error", sizeof(response->errorMsg) - 1);
        return ERROR_JSON_PARSE_FAILED;
    }

    // Extract basic fields
    cJSON *item = cJSON_GetObjectItem(root, "rsc");
    if (item && cJSON_IsNumber(item))
    {
        response->rsc = item->valueint;
    }

    safe_cjson_string_copy(cJSON_GetObjectItem(root, "rqi"), response->rqi, sizeof(response->rqi));
    safe_cjson_string_copy(cJSON_GetObjectItem(root, "fr"), response->fr, sizeof(response->fr));
    safe_cjson_string_copy(cJSON_GetObjectItem(root, "to"), response->to, sizeof(response->to));

    // Check if response is successful
    response->isSuccess = IS_SUCCESS_CODE(response->rsc);

    if (!response->isSuccess)
    {
        strncpy(response->errorMsg, getResponseStatusMessage(response->rsc),
                sizeof(response->errorMsg) - 1);
    }

    // Extract payload content (pc)
    cJSON *pc = cJSON_GetObjectItem(root, "pc");
    if (pc && cJSON_IsObject(pc))
    {
        // Extract resource URI
        safe_cjson_string_copy(cJSON_GetObjectItem(pc, "m2m:uri"),
                               response->resourceUri, sizeof(response->resourceUri));

        if (strlen(response->resourceUri) > 0)
        {
            Extract_Resource_ID_From_URI(response->resourceUri, response->resourceId,
                                         sizeof(response->resourceId));
        }

        // Try to extract AE-ID if this is AE creation response
        cJSON *m2m_ae = cJSON_GetObjectItem(pc, "m2m:ae");
        if (m2m_ae && cJSON_IsObject(m2m_ae))
        {
            safe_cjson_string_copy(cJSON_GetObjectItem(m2m_ae, "aei"),
                                   response->aeid, sizeof(response->aeid));
        }

        // If no aeid found yet, try to extract from URI
        if (strlen(response->aeid) == 0 && strlen(response->resourceUri) > 0)
        {
            Extract_Resource_ID_From_URI(response->resourceUri, response->aeid, sizeof(response->aeid));
        }
    }

    cJSON_Delete(root);
    return 0;
}

/**
 * @brief Decode notification from platform using cJSON
 */
int MQTTMessageHandler_Decode_Notification(const char *jsonPayload, DecodedNotification *notification)
{
    if (!jsonPayload || !notification)
    {
        return ERROR_INVALID_RESPONSE;
    }

    DecodedNotification_Init(notification);

    // Parse JSON
    cJSON *root = cJSON_Parse(jsonPayload);
    if (!root)
    {
        strncpy(notification->errorMsg, "JSON parse error", sizeof(notification->errorMsg) - 1);
        return ERROR_JSON_PARSE_FAILED;
    }

    // Extract basic fields
    cJSON *item = cJSON_GetObjectItem(root, "op");
    if (item && cJSON_IsNumber(item))
    {
        notification->op = item->valueint;
    }

    safe_cjson_string_copy(cJSON_GetObjectItem(root, "rqi"), notification->rqi, sizeof(notification->rqi));
    safe_cjson_string_copy(cJSON_GetObjectItem(root, "fr"), notification->fr, sizeof(notification->fr));
    safe_cjson_string_copy(cJSON_GetObjectItem(root, "to"), notification->to, sizeof(notification->to));

    // Check if this is a NOTIFY operation
    if (notification->op != OP_NOTIFY)
    {
        notification->isValid = false;
        strncpy(notification->errorMsg, "Not a NOTIFY operation", sizeof(notification->errorMsg) - 1);
        cJSON_Delete(root);
        return ERROR_INVALID_RESPONSE;
    }

    // Extract payload content (pc)
    cJSON *pc = cJSON_GetObjectItem(root, "pc");
    if (!pc || !cJSON_IsObject(pc))
    {
        notification->isValid = false;
        strncpy(notification->errorMsg, "Missing 'pc' field", sizeof(notification->errorMsg) - 1);
        cJSON_Delete(root);
        return ERROR_INVALID_RESPONSE;
    }

    // Extract m2m:sgn (notification structure)
    cJSON *sgn = cJSON_GetObjectItem(pc, "m2m:sgn");
    if (!sgn || !cJSON_IsObject(sgn))
    {
        notification->isValid = false;
        strncpy(notification->errorMsg, "Missing 'm2m:sgn' field", sizeof(notification->errorMsg) - 1);
        cJSON_Delete(root);
        return ERROR_INVALID_RESPONSE;
    }

    // Extract subscription reference (sur)
    safe_cjson_string_copy(cJSON_GetObjectItem(sgn, "sur"), notification->sur, sizeof(notification->sur));

    // Extract notification event type (net)
    item = cJSON_GetObjectItem(sgn, "net");
    if (item && cJSON_IsNumber(item))
    {
        notification->net = item->valueint;
    }

    // Check for nev structure (nested format)
    cJSON *rep = NULL;
    cJSON *nev = cJSON_GetObjectItem(sgn, "nev");

    if (nev && cJSON_IsObject(nev))
    {
        // Extract net from nev if not already set
        if (notification->net == 0)
        {
            item = cJSON_GetObjectItem(nev, "net");
            if (item && cJSON_IsNumber(item))
            {
                notification->net = item->valueint;
            }
        }

        // Extract representation (rep) from nev
        rep = cJSON_GetObjectItem(nev, "rep");
        if (!rep || !cJSON_IsObject(rep))
        {
            notification->isValid = false;
            strncpy(notification->errorMsg, "Missing 'rep' field in nev", sizeof(notification->errorMsg) - 1);
            cJSON_Delete(root);
            return ERROR_INVALID_RESPONSE;
        }
    }
    // Direct rep format (no nev wrapper)
    else
    {
        rep = cJSON_GetObjectItem(sgn, "rep");
        if (!rep || !cJSON_IsObject(rep))
        {
            notification->isValid = false;
            strncpy(notification->errorMsg, "Missing 'rep' field", sizeof(notification->errorMsg) - 1);
            cJSON_Delete(root);
            return ERROR_INVALID_RESPONSE;
        }
    }

    // Check for content instance (m2m:cin) - most common case
    cJSON *m2m_cin = cJSON_GetObjectItem(rep, "m2m:cin");
    if (m2m_cin && cJSON_IsObject(m2m_cin))
    {
        // Extract content data (con) - this is the actual command/data
        safe_cjson_string_copy(cJSON_GetObjectItem(m2m_cin, "con"),
                               notification->contentData, sizeof(notification->contentData));

        // Extract resource info
        safe_cjson_string_copy(cJSON_GetObjectItem(m2m_cin, "ri"),
                               notification->resourceId, sizeof(notification->resourceId));

        item = cJSON_GetObjectItem(m2m_cin, "ty");
        if (item && cJSON_IsNumber(item))
        {
            notification->resourceType = item->valueint;
        }

        notification->isValid = true;
    }
    // Check for container (m2m:cnt)
    else
    {
        cJSON *m2m_cnt = cJSON_GetObjectItem(rep, "m2m:cnt");
        if (m2m_cnt && cJSON_IsObject(m2m_cnt))
        {
            safe_cjson_string_copy(cJSON_GetObjectItem(m2m_cnt, "ri"),
                                   notification->resourceId, sizeof(notification->resourceId));

            item = cJSON_GetObjectItem(m2m_cnt, "ty");
            if (item && cJSON_IsNumber(item))
            {
                notification->resourceType = item->valueint;
            }

            notification->isValid = true;
        }
        else
        {
            notification->isValid = false;
            strncpy(notification->errorMsg, "Unknown resource type in 'rep'", sizeof(notification->errorMsg) - 1);
            cJSON_Delete(root);
            return ERROR_INVALID_RESPONSE;
        }
    }

    cJSON_Delete(root);
    return 0;
}

bool MQTTMessageHandler_Is_Success_Response(int rsc)
{
    return IS_SUCCESS_CODE(rsc);
}

int MQTTMessageHandler_Extract_AEID(const DecodedResponse *response, char *output, size_t output_size)
{
    if (!response || !output || output_size == 0)
    {
        return ERROR_INVALID_RESPONSE;
    }

    strncpy(output, response->aeid, output_size - 1);
    output[output_size - 1] = '\0';
    return 0;
}

int MQTTMessageHandler_Extract_Resource_ID(const DecodedResponse *response, char *output, size_t output_size)
{
    if (!response || !output || output_size == 0)
    {
        return ERROR_INVALID_RESPONSE;
    }

    strncpy(output, response->resourceId, output_size - 1);
    output[output_size - 1] = '\0';
    return 0;
}

int MQTTMessageHandler_Extract_Command_Data(const DecodedNotification *notification, char *output, size_t output_size)
{
    if (!notification || !output || output_size == 0)
    {
        return ERROR_INVALID_RESPONSE;
    }

    strncpy(output, notification->contentData, output_size - 1);
    output[output_size - 1] = '\0';
    return 0;
}

void MQTTMessageHandler_Print_Decoded_Response(const DecodedResponse *response, void (*print_func)(const char *))
{
    if (!response || !print_func)
        return;

    char buffer[512];

    snprintf(buffer, sizeof(buffer), "Response Status Code (rsc): %d - %s",
             response->rsc, getResponseStatusMessage(response->rsc));
    print_func(buffer);

    snprintf(buffer, sizeof(buffer), "Request Identifier (rqi): %s", response->rqi);
    print_func(buffer);

    snprintf(buffer, sizeof(buffer), "From (fr): %s", response->fr);
    print_func(buffer);

    snprintf(buffer, sizeof(buffer), "To (to): %s", response->to);
    print_func(buffer);

    snprintf(buffer, sizeof(buffer), "Success: %s", response->isSuccess ? "YES" : "NO");
    print_func(buffer);

    if (!response->isSuccess)
    {
        snprintf(buffer, sizeof(buffer), "Error Message: %s", response->errorMsg);
        print_func(buffer);
    }

    if (strlen(response->resourceUri) > 0)
    {
        snprintf(buffer, sizeof(buffer), "Resource URI: %s", response->resourceUri);
        print_func(buffer);
    }

    if (strlen(response->resourceId) > 0)
    {
        snprintf(buffer, sizeof(buffer), "Resource ID: %s", response->resourceId);
        print_func(buffer);
    }

    if (strlen(response->aeid) > 0)
    {
        snprintf(buffer, sizeof(buffer), "AE-ID: %s", response->aeid);
        print_func(buffer);
    }

    print_func("======================================\n");
}

void MQTTMessageHandler_Print_Decoded_Notification(const DecodedNotification *notification, void (*print_func)(const char *))
{
    if (!notification || !print_func)
        return;

    char buffer[512];

    snprintf(buffer, sizeof(buffer), "Operation (op): %d - %s",
             notification->op, getOperationName(notification->op));
    print_func(buffer);

    snprintf(buffer, sizeof(buffer), "Request Identifier (rqi): %s", notification->rqi);
    print_func(buffer);

    snprintf(buffer, sizeof(buffer), "From (fr): %s", notification->fr);
    print_func(buffer);

    snprintf(buffer, sizeof(buffer), "To (to): %s", notification->to);
    print_func(buffer);

    snprintf(buffer, sizeof(buffer), "Valid: %s", notification->isValid ? "YES" : "NO");
    print_func(buffer);

    if (!notification->isValid)
    {
        snprintf(buffer, sizeof(buffer), "Error Message: %s", notification->errorMsg);
        print_func(buffer);
    }
    else
    {
        snprintf(buffer, sizeof(buffer), "Notification Event Type (net): %d", notification->net);
        print_func(buffer);

        if (strlen(notification->sur) > 0)
        {
            snprintf(buffer, sizeof(buffer), "Subscription Reference (sur): %s", notification->sur);
            print_func(buffer);
        }

        if (strlen(notification->resourceId) > 0)
        {
            snprintf(buffer, sizeof(buffer), "Resource ID: %s", notification->resourceId);
            print_func(buffer);
        }

        if (notification->resourceType > 0)
        {
            snprintf(buffer, sizeof(buffer), "Resource Type (ty): %d - %s",
                     notification->resourceType,
                     getResourceTypeName(notification->resourceType));
            print_func(buffer);
        }

        if (strlen(notification->contentData) > 0)
        {
            print_func("Content Data (con):");
            print_func(notification->contentData);
        }
    }
}
