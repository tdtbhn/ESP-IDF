#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Doc template /spiffs/config/VNPT.html, thay placeholder __DEVICE_QR_SVG__
// bang QR code lien ket thiet bi (deviceId/deviceName lay tu SN), ghi ket qua
// ra /spiffs/config/vnpt_portal.html - file thuc su duoc web portal phuc vu.
// Can goi sau khi app_device_init() da co SN.
esp_err_t qr_portal_render(void);

#ifdef __cplusplus
}
#endif
