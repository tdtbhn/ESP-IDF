#pragma once

#include <stddef.h>
#include "esp_err.h"
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DATA_LOGIN_JSON_PATH "/spiffs/config/data_login.json"
typedef struct {
    char ssid[64];         /* Tên WiFi */
    char password[32];     /* Mật khẩu WiFi */
    char deviceName[128];       /* Tên thiết bị */
    char deviceID[128];          /* ID thiết bị */
    char token[256];            /* Token xác thực */
    char appName[128];          /* Tên ứng dụng */
    char AE_ID[64];             /* Application Entity ID */
    int resetFactory;          /* Cờ reset factory */
    char ri_platform[64];       /* Resource Identifier platform */
    char ri_application[64];    /* Resource Identifier application */
    char ipIoTStatic[32];       /* Địa chỉ IP tĩnh IoT */
    char networkMode[32];       /* Chế độ mạng */
    char Model[64];             /* Model */
    char ModelDevice[64];       /* Model thiết bị */
    char brandName[64];         /* Tên thương hiệu */
    char voiceVersion[32];      /* Phiên bản giọng nói */
    int volume;                  /* Mức âm lượng */
    char voiceRegion[16];       /* Giọng nói miền */
    char end[16];               /* Cờ kết thúc file ("save") */
} Data_Login_t ;


esp_err_t update_data_login(Data_Login_t *data);
Data_Login_t *get_data_login(void);
void print_data_login(void);
esp_err_t save_volume_to_data_login(int volume);
esp_err_t save_region_to_data_login(const char *region);
int  is_reset_factory_flag_set(void);
esp_err_t set_reset_factory_flag(void);
esp_err_t clear_reset_factory_flag(void);
esp_err_t reset_factory(void);
esp_err_t wifi_ctrl_config_json_save(const char *ssid, const char *password);
esp_err_t wifi_ctrl_config_json_load(char *ssid, size_t ssid_sz, char *password, size_t pass_sz);

extern Data_Login_t g_data_login;

#ifdef __cplusplus
}
#endif
