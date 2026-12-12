#include "config_bank.h"
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"

#define TAG_CONFIG_BANK "CONFIG_BANK"

/**
 * @brief Helper function to extract BrandName and Voice version from data feild of command JSON
 * @param cmd_doc JSON document containing the command
 * @return BrandVoiceConfig struct containing BrandName and VoiceVersion
 * @author ThangDH
 * @example 
 * "data": { 
        "BrandName":"BIDV/MSB/SoBanHang",
        "VoiceVersion":"1.0.1",
        "Statement": {
        "Effect": "Allow",
        "Action": "iot:UPDATE",
        "Resource": "https://stagingapionehome.vnpt-technology.vn/api/files/download?type=2&fileName=PaymentSpeaker1.0.1.tar.gz",//URL download voice
        "FileName": "voiceBIDV.1.0.1.zip",
        "Size": "16355",
        "KeyValue": "",
        "Device": ""
    }
 */
BrandVoiceConfig Get_Config_From_Cmd(cJSON *cmd_doc)
{
    BrandVoiceConfig config = {NULL, NULL};
    
    // Navigate: cmd_doc -> dataMessage -> properties -> data
    cJSON *dataMessage = cJSON_GetObjectItem(cmd_doc, "dataMessage");
    if (dataMessage == NULL) {
        ESP_LOGE(TAG_CONFIG_BANK, "Get_Config_From_Cmd: dataMessage field not found");
        return config;
    }
    
    cJSON *properties = cJSON_GetObjectItem(dataMessage, "properties");
    if (properties == NULL) {
        ESP_LOGE(TAG_CONFIG_BANK, "Get_Config_From_Cmd: properties field not found");
        return config;
    }
    
    cJSON *data = cJSON_GetObjectItem(properties, "data");
    if (data == NULL) {
        ESP_LOGE(TAG_CONFIG_BANK, "Get_Config_From_Cmd: data field not found");
        return config;
    }
    
    // Extract BrandName from data
    cJSON *brandName = cJSON_GetObjectItem(data, "BrandName");
    if (brandName && brandName->valuestring) {
        config.brandName = brandName->valuestring;
    } else {
        ESP_LOGE(TAG_CONFIG_BANK, "Get_Config_From_Cmd: BrandName not found");
    }
    
    // Extract VoiceVersion from data
    cJSON *voiceVersion = cJSON_GetObjectItem(data, "VoiceVersion");
    if (voiceVersion && voiceVersion->valuestring) {
        config.voiceVersion = voiceVersion->valuestring;
    } else {
        ESP_LOGE(TAG_CONFIG_BANK, "Get_Config_From_Cmd: VoiceVersion not found");
    }
    return config;
}

/**
 * @brief function to save config to file DataLogin
 * 
 * @param config Pointer to BrandVoiceConfig struct containing the config to save
 * @return int 
 */
int Save_Config(const BrandVoiceConfig *config)
{
    if (config == NULL) {
        ESP_LOGE(TAG_CONFIG_BANK, "Save_Config: config is NULL");
        return -1;
    }
    /* Preserve other fields: load current data_login from storage first */
    get_data_login();

    if (config->brandName) {
        strncpy(g_data_login.brandName, config->brandName, sizeof(g_data_login.brandName) - 1);
        g_data_login.brandName[sizeof(g_data_login.brandName) - 1] = '\0';
    }
    if (config->voiceVersion) {
        strncpy(g_data_login.voiceVersion, config->voiceVersion, sizeof(g_data_login.voiceVersion) - 1);
        g_data_login.voiceVersion[sizeof(g_data_login.voiceVersion) - 1] = '\0';
    }

    return update_data_login(&g_data_login);
}

int Set_Default_Config(void)
{
    get_data_login();
    strncpy(g_data_login.brandName, "default", sizeof(g_data_login.brandName) - 1);
    g_data_login.brandName[sizeof(g_data_login.brandName) - 1] = '\0';
    strncpy(g_data_login.voiceVersion, "default", sizeof(g_data_login.voiceVersion) - 1);
    g_data_login.voiceVersion[sizeof(g_data_login.voiceVersion) - 1] = '\0';

    return update_data_login(&g_data_login);
}

BrandVoiceConfig Get_Config(void)
{
    BrandVoiceConfig temp = {NULL, NULL};
    get_data_login();

    temp.brandName = g_data_login.brandName;
    temp.voiceVersion = g_data_login.voiceVersion;

    return temp;
}