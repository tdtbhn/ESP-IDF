#ifndef __MESSAGE__
#define __MESSAGE__

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include "error_code.h"
#include "cJSON.h"
#include "data_login.h"

#define API_NAME "vn.vnpttech.agritech" // Default Application ID for oneM2M
#define JSON_BUFFER_SIZE 2048
#define MAX_STRING_LENGTH 256
#define MAX_PATH_LENGTH 2048

#define typeMessageControlRev "control"
#define typeMessageCommissionRev "commission"
#define typeMessageUpdateFirmwareRev "updateFirmware"
#define typeMessageSetBrandNameBankRev "configBrandName" // ThangDH
#define typeMessageUpdateVoice "updateVoice" // ThangDH


#define commandRemovePaymentSpeakerRev "removePaymentSpeaker"
#define commandPlaySpeakerRev "playSpeaker"
#define commandPlayTransactionHistory "transactionHistory"
#define commandRequestUpdatePaymentSpeakerRev "requestUpdatePaymentSpeaker"


typedef struct 
{
    char *brandName;
    char *voiceVersion;
} BrandVoiceConfig;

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
        /* used to RETRIEVE an existing subscription's "ri" when CREATE
         * comes back with rsc=4105 (already exists) instead of m2m:sub */
        char application_retrieve[MAX_STRING_LENGTH];
        char platform_retrieve[MAX_STRING_LENGTH];
    } subscription;

    char contentInstance[MAX_STRING_LENGTH];
    char deviceStatus[MAX_STRING_LENGTH];
    char deviceTelemetry[MAX_STRING_LENGTH];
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
    char ri_platform[MAX_STRING_LENGTH];
    char ri_application[MAX_STRING_LENGTH];
    char last_rqi_sur[MAX_STRING_LENGTH];
} DeviceConfig;

typedef struct
{
    const char *commandId;
    const char *name;
    const char *commandType;
    const char *recordId;
} CommandResponseMeta;

typedef struct
{
    const char *deviceId;
    const char *deviceName;
    const char *status;
    const char *resetFactory;
    const char *macWifi;
    const char *uid;
    const char *wifiSsid;
    const char *ipLocal;
    const char *firmwareVersion;
    /* Version goi voice general (lenh updateVoice), doc tu file rieng tren
     * SPIFFS - khac voiceVersion ben duoi la version goi giong theo bank. */
    const char *voiceGeneralVersion;
    int volumeSpeaker;
    const char *cellularBrand;
    int batteryPercent;
    const char *batteryLevel;
    int networkRssi;
    const char *networkMode;
    const char *model;
    const char *modelDevice;
    unsigned long buildTime;
    const char *brandName;
    const char *voiceVersion;
    int buzzerState;
    int buzzerVolume;
} DeviceStatusPayload;

typedef struct
{
    char status[16];
    char resetFactory[8];
    char macWifi[18];
    char uid[64];
    char wifiSsid[33];
    char ipLocal[32];
    char firmwareVersion[64];
    char voiceGeneralVersion[32]; /* = AUDIO_VERSION_LEN cua update_vocie */
    char batteryLevel[16];
    char networkMode[4];
    char model[64];
    char modelDevice[64];
    char brandName[64];
    char voiceVersion[64];
} DeviceStatusRuntimeFields;

extern RequestIdentifiers requestIds;
extern ResourceNames resourceNames;
extern DeviceConfig deviceConfig;

/* Message builder API - create JSON payloads for oneM2M operations */
void PlatformMessenger_Init(void);

int PlatformMessenger_Request_Create_AEID(char *output, size_t output_size);
int PlatformMessenger_Request_Get_AEID(char *output, size_t output_size);
int PlatformMessenger_Request_Create_Container_Platform(char *output, size_t output_size);
int PlatformMessenger_Request_Create_Subscription_Platform(char *output, size_t output_size);
int PlatformMessenger_Request_Get_Subscription_Platform(char *output, size_t output_size);
int PlatformMessenger_Request_Create_Container_Application(char *output, size_t output_size);
int PlatformMessenger_Request_Create_Subscription_Application(char *output, size_t output_size);
int PlatformMessenger_Request_Get_Subscription_Application(char *output, size_t output_size);
int PlatformMessenger_Request_Create_Container_Telemetry(char *output, size_t output_size);

int PlatformMessenger_Send_Content_Instance_Telemetry(const char *strContent, const char *rqi,
                                                     char *output, size_t output_size);
int PlatformMessenger_Send_Content_Instance_Command(const char *strContent,
                                                    char *output, size_t output_size);
int PlatformMessenger_Send_Status_Connected(char *output, size_t output_size);

int PlatformMessenger_Build_ContentInstance_Envelope(const char *from, const char *requestId,
                                                     const char *to, const char *token,
                                                     const char *content,
                                                     char *output, size_t output_size);
int PlatformMessenger_Build_Command_Envelope(const CommandResponseMeta *meta,
                                             const char *responseData,
                                             char *output, size_t output_size);
int PlatformMessenger_Build_ResponseData_PlaySpeaker(bool status, const char *errorCode,
                                                     const char *dataJson,
                                                     char *output, size_t output_size);
int PlatformMessenger_Build_ResponseData_Commission(bool status, const char *errorCode,
                                                    unsigned long timestamp,
                                                    char *output, size_t output_size);
int PlatformMessenger_Build_ResponseData_UpdateFirmwareOta(bool success, const char *errorCode,
                                                           unsigned long timestamp,
                                                           char *output, size_t output_size);
int PlatformMessenger_Build_Data_RemovePaymentSpeaker(char *output, size_t output_size);
int PlatformMessenger_Build_Data_Request_Transaction_History(int numCount,
                                                             const char *transactionId,
                                                             char *output, size_t output_size);
int PlatformMessenger_Build_Data_DeviceStatus(const DeviceStatusPayload *payload,
                                              bool includeNetworkMode,
                                              bool includeBrandVoice,
                                              char *output, size_t output_size);
int PlatformMessenger_Build_Data_BatteryUpdate(int batteryPercent,
                                               char *output, size_t output_size);
int PlatformMessenger_Build_Response_To_Platform_Ack(const char *incomingRqi,
                                                     char *output, size_t output_size);

int PlatformMessenger_Generate_Request_ID(const char *prefix, char *output, size_t output_size);
const char *PlatformMessenger_Get_Network_Mode(void);
const char *PlatformMessenger_Get_Active_Network_Mode(void);
const char *PlatformMessenger_Get_Active_Connectivity_Type(void);
const char *PlatformMessenger_Get_Runtime_Status(void);
const char *PlatformMessenger_Get_Runtime_Battery_Level(int battery_percent);
int PlatformMessenger_Fill_Runtime_DeviceStatusPayload(DeviceStatusPayload *payload,
                                                       DeviceStatusRuntimeFields *fields,
                                                       const BrandVoiceConfig *config);

void PlatformMessenger_Set_Device_Config(const char *deviceId, const char *deviceName,
                                        const char *accessToken, const char *cseId,
                                        const char *cseName);

void PlatformMessenger_Update_AEID(const char *aeid);

/* Subscription RI helpers */
int PlatformMessenger_Store_RI_Platform(const char *ri);
int PlatformMessenger_Store_RI_Application(const char *ri);
bool PlatformMessenger_Sur_Matches(const char *sur);
int PlatformMessenger_Handle_Subscription_Response(cJSON *m2m_sub, bool isPlatform);
int PlatformMessenger_Store_Last_Rqi(const char *rqi);



#endif // __MESSAGE_JSON__
