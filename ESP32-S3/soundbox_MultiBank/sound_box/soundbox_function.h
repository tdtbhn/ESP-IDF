#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// audio message
typedef enum {
    MSG_AUDIO_AD_NO_MONEY = 0x01,
    MSG_AUDIO_AD_FIRST_MONEY = 0x02,
    MSG_AUDIO_AD_END_MONEY = 0x03,
    MSG_AUDIO_SEC_CODE_MONEY = 0x04,
    MSG_AUDIO_BAND_MONEY = 0x05,
    MSG_AUDIO_CMD_DEVICE = 0x06,
    MSG_AUDIO_CMD_UPDATE = 0x07,
    MSG_AUDIO_CMD_REBOOT = 0x08,
    MSG_AUDIO_CMD_PUSHAD = 0x09,
    MSG_AUDIO_CMD_FOTA = 0x0A,
}audioid_enum;


int32_t mqtt_message_raw(void *pClient, char *message, void *pUserData);
char *prvGetMoneyTTS(uint64_t vale , char *fliename);
char *prvGetSECCODETTS(uint64_t vale , char *fliename, int len);
char *prvGetVoltageTTS(uint8_t voltagePercent);
char* prvGetRssiTTS(int rssi);

int _report_result(char *re_request_id, char *device_id, uint64_t timestamp, bool state);
int _report_result_device_info(char *re_request_id, char *device_id);

int unzip_audioflie(const char *zip_file_path);

// Handle incoming command content (called from process_task or mqtt_message_raw)
// Pass parsed `content` object plus metadata to avoid reparsing the whole JSON.
void soundbox_handle_cmd_message(void *content, const char *request_id, const char *command, int mode, int priority);
void download_worker_create(void);
/**
 * @brief      Read resource version from resource_list.json file
 * @param[out] version     Buffer to store the version string
 * @param[in]  len         Length of the version buffer
 * @return     ESP_OK on success, ESP_FAIL on error
 */
esp_err_t soundbox_read_resource_version(char *version, size_t len);

/**
 * @brief      Save resource version to resource_list.json file
 * @param[in]  version     Version string to save
 * @return     ESP_OK on success, ESP_FAIL on error
 */
esp_err_t soundbox_save_resource_version(const char *version);

#ifdef __cplusplus
}
#endif
