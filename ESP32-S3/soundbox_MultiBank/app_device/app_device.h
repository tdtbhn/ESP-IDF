#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// ===== Product identity =====

#define MODEL_DEVICE         "PS21VP"
#define VERSION_FIRMWARE      "VNT.1.1.1"


// Fill SN (from dev_info) and IMEI (MAC-derived) into caller buffers
void get_mac_sn_imei(char sn_out[32], char imei_out[32]);

// Cache SN/IMEI once at boot (call before MQTT/OTA use them)
void app_device_init(void);

// Cached identity (valid after app_device_init)
char *app_device_sn(void);
char *app_device_imei(void);

#ifdef __cplusplus
}
#endif
