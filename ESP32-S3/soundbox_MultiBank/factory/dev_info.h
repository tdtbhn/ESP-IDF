#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include "esp_err.h"
#include "time.h"

typedef struct {
    char device_sn[20];   /* SN goc, nap trong factory mode - ban tin khong sua duoc */
    char config_sn[20];   /* SN do may chu dat qua SET_SN, rong = chua cau hinh */
    char client_id[20];
} device_info_t;

esp_err_t config_manager_init(void);
uint8_t config_get_language();
void config_language_info(uint8_t language);

int _init_device_info(void);
char *_get_device_sn(void);   // SN thiet bi DANG DUNG (bien RAM nap luc boot): la SN cau hinh neu may chu da gui SET_SN, con lai la SN goc. Moi noi sinh dinh danh deu doc qua day. LUON tra con tro hop le, chuoi rong khi chua co - khong bao gio NULL. Muon lay rieng SN goc thi doc appDevinfoSnGet()->device_sn.

// NVS-backed device info API
esp_err_t appDevinfoSnGet(device_info_t *info);
esp_err_t appDevinfoSnSet(const char *sn);          // Ghi SN GOC xuong NVS. Chi factory mode / AT duoc goi - KHONG dung cho ban tin SET_SN.
esp_err_t appDevinfoConfigSnSet(const char *sn);    // Ghi SN cau hinh (khoa NVS rieng) va cap nhat bien RAM. Goi tu message_mqtt khi nhan SET_SN. Khong dung toi SN goc.
esp_err_t appDevinfoClientIdSet(const char *cid);
esp_err_t appDevinfoSnErase(void);
int get_app_softerware_version(char version[32]);
#ifdef __cplusplus
}

#endif
