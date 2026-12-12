#ifndef __ERROR_CODE__
#define __ERROR_CODE__

#ifdef __cplusplus
extern "C"
{
#endif

/********************************************************************************
 * OneM2M Response Status Codes (rsc)
 * Based on: ONE IoT Platform Specification
 ********************************************************************************/

// ==================== 2xxx: Success Codes ====================
#define RSC_OK 2000      // OK - Request processed successfully
#define RSC_CREATED 2001 // Created - Resource created successfully
#define RSC_DELETED 2002 // Deleted - Resource deleted successfully
#define RSC_UPDATED 2004 // Updated - Resource updated successfully

// ==================== 4xxx: Client Error Codes ====================
#define RSC_BAD_REQUEST 4000                                 // Bad Request - Malformed request
#define RSC_NOT_FOUND 4004                                   // Not Found - Resource does not exist
#define RSC_OPERATION_NOT_ALLOWED 4005                       // Operation Not Allowed
#define RSC_REQUEST_TIMEOUT 4008                             // Request Timeout
#define RSC_SUBSCRIPTION_CREATOR_HAS_NO_PRIVILEGE 4101       // Subscription creator has no privilege
#define RSC_CONTENTS_UNACCEPTABLE 4102                       // Contents unacceptable
#define RSC_ORIGINATOR_HAS_NO_PRIVILEGE 4103                 // Originator has no privilege
#define RSC_CONFLICT 4105                                    // Conflict - Resource already exists
#define RSC_INTERNAL_SERVER_ERROR 4106                       // Internal server error
#define RSC_TARGET_NOT_REACHABLE 4110                        // Target not reachable
#define RSC_RECEIVER_HAS_NO_PRIVILEGES 4111                  // Receiver has no privileges
#define RSC_ALREADY_EXISTS 4105                              // Already exists (same as CONFLICT)
#define RSC_TARGET_NOT_SUBSCRIBABLE 4203                     // Target not subscribable
#define RSC_SUBSCRIPTION_VERIFICATION_INITIATION_FAILED 4204 // Subscription verification failed
#define RSC_SUBSCRIPTION_HOST_HAS_NO_PRIVILEGE 4205          // Subscription host has no privilege
#define RSC_NON_BLOCKING_REQUEST_NOT_SUPPORTED 4206          // Non-blocking request not supported
#define RSC_EXTENAL_OBJECT_NOT_REACHABLE 4210                // External object not reachable
#define RSC_EXTENAL_OBJECT_NOT_FOUND 4211                    // External object not found
#define RSC_MAX_NUMBER_OF_MEMBER_EXCEEDED 4212               // Max number of members exceeded
#define RSC_INVALID_CMD_TYPE 4213                            // Invalid command type
#define RSC_INSUFFICIENT_ARGUMENTS 4214                      // Insufficient arguments
#define RSC_MGMT_SESSION_CANNOT_BE_ESTABLISHED 4215          // Management session cannot be established
#define RSC_MGMT_SESSION_ESTABLISHMENT_TIMEOUT 4216          // Management session establishment timeout
#define RSC_INVALID_MGMT_SESSION_ID 4217                     // Invalid management session ID
#define RSC_UNSUPPORTED_OPTION 4218                          // Unsupported option

// ==================== 5xxx: Server Error Codes ====================
#define RSC_INTERNAL_ERROR 5000                                   // Internal error
#define RSC_NOT_IMPLEMENTED 5001                                  // Not implemented
#define RSC_TARGET_NOT_REACHABLE_5103 5103                        // Target not reachable
#define RSC_NO_PRIVILEGE 5105                                     // No privilege
#define RSC_ALREADY_EXISTS_5106 5106                              // Already exists
#define RSC_TARGET_NOT_SUBSCRIBABLE_5203 5203                     // Target not subscribable
#define RSC_SUBSCRIPTION_VERIFICATION_INITIATION_FAILED_5204 5204 // Subscription verification initiation failed
#define RSC_SUBSCRIPTION_HOST_HAS_NO_PRIVILEGE_5205 5205          // Subscription host has no privilege
#define RSC_NON_BLOCKING_REQUEST_NOT_SUPPORTED_5206 5206          // Non-blocking request not supported
#define RSC_EXTENAL_OBJECT_NOT_REACHABLE_5210 5210                // External object not reachable
#define RSC_EXTENAL_OBJECT_NOT_FOUND_5211 5211                    // External object not found
#define RSC_MAX_NUMBER_OF_MEMBER_EXCEEDED_5212 5212               // Max number of members exceeded
#define RSC_MEMBER_TYPE_INCONSISTENT 5213                         // Member type inconsistent
#define RSC_MGMT_CONVERSION_ERROR 5214                            // Management conversion error
#define RSC_MGMT_CANCELATION_FAILED 5215                          // Management cancellation failed
#define RSC_ALREADY_COMPLETE 5216                                 // Already complete
#define RSC_MGMT_COMMAND_NOT_CANCELLABLE 5217                     // Management command not cancellable

// ==================== Operation Codes (op) ====================
#define OP_CREATE 1   // Create
#define OP_RETRIEVE 2 // Retrieve
#define OP_UPDATE 3   // Update
#define OP_DELETE 4   // Delete
#define OP_NOTIFY 5   // Notify

// ==================== Resource Type (ty) ====================
#define TY_ACCESS_CONTROL_POLICY 1                // accessControlPolicy
#define TY_AE 2                                   // AE (Application Entity)
#define TY_CONTAINER 3                            // container
#define TY_CONTENT_INSTANCE 4                     // contentInstance
#define TY_CSE_BASE 5                             // CSEBase
#define TY_DELIVERY 6                             // delivery
#define TY_EVENT_CONFIG 7                         // eventConfig
#define TY_EXEC_INSTANCE 8                        // execInstance
#define TY_GROUP 9                                // group
#define TY_LOCATION_POLICY 10                     // locationPolicy
#define TY_M2M_SERVICE_SUBSCRIPTION_PROFILE 11    // m2mServiceSubscriptionProfile
#define TY_MGMT_CMD 12                            // mgmtCmd
#define TY_MGMT_OBJ 13                            // mgmtObj
#define TY_NODE 14                                // node
#define TY_POLLING_CHANNEL 15                     // pollingChannel
#define TY_REMOTE_CSE 16                          // remoteCSE
#define TY_REQUEST 17                             // request
#define TY_SCHEDULE 18                            // schedule
#define TY_SERVICE_SUBSCRIBED_APP_RULE 19         // serviceSubscribedAppRule
#define TY_SERVICE_SUBSCRIBED_NODE 20             // serviceSubscribedNode
#define TY_STATS_COLLECT 21                       // statsCollect
#define TY_STATS_CONFIG 22                        // statsConfig
#define TY_SUBSCRIPTION 23                        // subscription
#define TY_SEMANTIC_DESCRIPTOR 24                 // semanticDescriptor
#define TY_NOTIFICATION_TARGET_MGMT_POLICY_REF 25 // notificationTargetMgmtPolicyRef
#define TY_NOTIFICATION_TARGET_POLICY 26          // notificationTargetPolicy
#define TY_POLICY_DELETION_RULES 27               // policyDeletionRules
#define TY_FLEXCONTAINER 28                       // flexContainer
#define TY_TIME_SERIES 29                         // timeSeries
#define TY_TIME_SERIES_INSTANCE 30                // timeSeriesInstance
#define TY_ROLE 31                                // role
#define TY_TOKEN 32                               // token

// ==================== Notification Event Type (net) ====================
#define NET_RESOURCE_UPDATE 1             // Resource update
#define NET_RESOURCE_DELETE 2             // Resource delete
#define NET_CREATE_DIRECT_CHILD 3         // Create of direct child resource
#define NET_DELETE_DIRECT_CHILD 4         // Delete of direct child resource
#define NET_RETRIEVE_CONTAINER_NO_CHILD 5 // Retrieve of container with no child

// ==================== Custom Error Codes for ESP32 Agent ====================
#define ERROR_WIFI_CONNECTION_FAILED -1    // WiFi connection failed
#define ERROR_MQTT_CONNECTION_FAILED -2    // MQTT connection failed
#define ERROR_MQTT_PUBLISH_FAILED -3       // MQTT publish failed
#define ERROR_MQTT_SUBSCRIBE_FAILED -4     // MQTT subscribe failed
#define ERROR_JSON_PARSE_FAILED -5         // JSON parse failed
#define ERROR_JSON_SERIALIZE_FAILED -6     // JSON serialize failed
#define ERROR_INVALID_RESPONSE -7          // Invalid response from platform
#define ERROR_TIMEOUT -8                   // Operation timeout
#define ERROR_AEID_NOT_RECEIVED -9         // AEID not received from platform
#define ERROR_RESOURCE_CONFLICT -10        // Resource conflict detected
#define ERROR_COMMAND_PARSE_FAILED -11     // Command parse failed
#define ERROR_COMMAND_EXECUTION_FAILED -12 // Command execution failed
#define ERROR_TELEMETRY_SEND_FAILED -13    // Telemetry send failed
#define ERROR_SUBSCRIPTION_FAILED -14      // Subscription failed
#define ERROR_CONTAINER_CREATE_FAILED -15  // Container creation failed

// ==================== Helper Macros ====================
#define IS_SUCCESS_CODE(rsc) ((rsc) >= 2000 && (rsc) < 3000)
#define IS_CLIENT_ERROR(rsc) ((rsc) >= 4000 && (rsc) < 5000)
#define IS_SERVER_ERROR(rsc) ((rsc) >= 5000 && (rsc) < 6000)
#define IS_ERROR_CODE(rsc) ((rsc) >= 4000)

    // ==================== Status Message Helpers ====================
    static inline const char *getResponseStatusMessage(int rsc)
    {
        switch (rsc)
        {
        case RSC_OK:
            return "OK";
        case RSC_CREATED:
            return "Created";
        case RSC_DELETED:
            return "Deleted";
        case RSC_UPDATED:
            return "Updated";
        case RSC_BAD_REQUEST:
            return "Bad Request";
        case RSC_NOT_FOUND:
            return "Not Found";
        case RSC_OPERATION_NOT_ALLOWED:
            return "Operation Not Allowed";
        case RSC_REQUEST_TIMEOUT:
            return "Request Timeout";
        case RSC_CONFLICT:
            return "Conflict (Already Exists)";
        case RSC_INTERNAL_SERVER_ERROR:
            return "Internal Server Error";
        case RSC_TARGET_NOT_REACHABLE:
            return "Target Not Reachable";
        case RSC_INTERNAL_ERROR:
            return "Internal Error";
        case RSC_NOT_IMPLEMENTED:
            return "Not Implemented";
        default:
            return "Unknown Status Code";
        }
    }

    static inline const char *getOperationName(int op)
    {
        switch (op)
        {
        case OP_CREATE:
            return "CREATE";
        case OP_RETRIEVE:
            return "RETRIEVE";
        case OP_UPDATE:
            return "UPDATE";
        case OP_DELETE:
            return "DELETE";
        case OP_NOTIFY:
            return "NOTIFY";
        default:
            return "UNKNOWN";
        }
    }

    static inline const char *getResourceTypeName(int ty)
    {
        switch (ty)
        {
        case TY_AE:
            return "AE (Application Entity)";
        case TY_CONTAINER:
            return "Container";
        case TY_CONTENT_INSTANCE:
            return "Content Instance";
        case TY_SUBSCRIPTION:
            return "Subscription";
        case TY_CSE_BASE:
            return "CSE Base";
        case TY_GROUP:
            return "Group";
        case TY_NODE:
            return "Node";
        case TY_REMOTE_CSE:
            return "Remote CSE";
        case TY_FLEXCONTAINER:
            return "Flex Container";
        default:
            return "Unknown Resource Type";
        }
    }

#ifdef __cplusplus
}
#endif

#endif
