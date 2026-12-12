//
// Minimal NVS-backed device info implementation for soundbox factory
//

#include <stdio.h>
#include <string.h>
#include "esp_err.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "dev_info.h"
#include "time.h"
#include "esp_app_desc.h"
#include "fs_guard.h"

static const char *TAG = "CONFIG_MGR";

// NVS 命名空间与键名
#define NVS_NS_DEVICE_INFO   "device_info"
// SN GOC: nap trong factory mode, ban tin MQTT khong duoc sua. Dung cho
// GET_SN_ORIGINAL va lam SN du phong khi chua co SN cau hinh.
#define NVS_KEY_SN           "device_sn"
// SN CAU HINH: may chu dat qua ban tin SET_SN. Luu khoa rieng de khong de len
// SN goc. Khi co gia tri, day moi la SN thiet bi dung de sinh dinh danh.
#define NVS_KEY_SN_CONFIG    "config_sn"
#define NVS_KEY_CLIENT_ID    "client_id"
#define NVS_KEY_LANGUAGE     "language"

// 兼容旧 IDF：若未定义这些错误码，则降级为 ESP_FAIL
#ifndef ESP_FAIL
#define ESP_FAIL (-1)
#endif
#ifndef ESP_ERR_INVALID_ARG
#define ESP_ERR_INVALID_ARG ESP_FAIL
#endif
#ifndef ESP_ERR_NOT_FOUND
#define ESP_ERR_NOT_FOUND   ESP_FAIL
#endif

static bool prvinfoflag = false;
static device_info_t g_dev_info = {0};

// 确保 NVS 初始化（幂等）
static esp_err_t ensure_nvs_ready(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        (void)nvs_flash_erase();
        err = nvs_flash_init();
    }
    return err;
}

// 读取设备信息（SN / client_id）
esp_err_t appDevinfoSnGet(device_info_t *info)
{
    if (!info) return ESP_ERR_INVALID_ARG;

    esp_err_t err = ensure_nvs_ready();
    if (err != ESP_OK) return err;

    nvs_handle_t h;
    err = nvs_open(NVS_NS_DEVICE_INFO, NVS_READONLY, &h);
    if (err != ESP_OK) return err;

    size_t sz = sizeof(info->device_sn);
    err = nvs_get_str(h, NVS_KEY_SN, info->device_sn, &sz);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        info->device_sn[0] = '\0';
    } else if (err != ESP_OK) {
        nvs_close(h);
        return err;
    }

    sz = sizeof(info->config_sn);
    err = nvs_get_str(h, NVS_KEY_SN_CONFIG, info->config_sn, &sz);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        info->config_sn[0] = '\0';   // chua tung nhan SET_SN -> thiet bi dung SN goc
    } else if (err != ESP_OK) {
        nvs_close(h);
        return err;
    }

    sz = sizeof(info->client_id);
    err = nvs_get_str(h, NVS_KEY_CLIENT_ID, info->client_id, &sz);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        info->client_id[0] = '\0';
    } else if (err != ESP_OK) {
        nvs_close(h);
        return err;
    }

    nvs_close(h);
    return (info->device_sn[0] || info->config_sn[0] || info->client_id[0]) ? ESP_OK : ESP_ERR_NOT_FOUND;
}

// 保存 SN
esp_err_t appDevinfoSnSet(const char *sn)
{
    if (!sn || !sn[0]) return ESP_ERR_INVALID_ARG;
    esp_err_t err = ensure_nvs_ready();
    if (err != ESP_OK) return err;

    nvs_handle_t h; err = nvs_open(NVS_NS_DEVICE_INFO, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_str(h, NVS_KEY_SN, sn);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err == ESP_OK) {
        strncpy(g_dev_info.device_sn, sn, sizeof(g_dev_info.device_sn)-1);
        g_dev_info.device_sn[sizeof(g_dev_info.device_sn)-1] = '\0';
        // RAM da khop NVS -> thiet bi coi nhu co thong tin hop le. Khong dat lai
        // co nay thi no ket o true suot phien sau khi nap SN mac dinh luc boot.
        prvinfoflag = false;
    }
    return err;
}

// Ghi SN do may chu cau hinh qua SET_SN. Ghi khoa NVS rieng nen SN goc van con
// nguyen, GET_SN_ORIGINAL doc lai duoc. Cap nhat luon bien RAM vi tu day day la
// SN thiet bi dung.
esp_err_t appDevinfoConfigSnSet(const char *sn)
{
    if (!sn || !sn[0]) return ESP_ERR_INVALID_ARG;
    esp_err_t err = ensure_nvs_ready();
    if (err != ESP_OK) return err;

    nvs_handle_t h; err = nvs_open(NVS_NS_DEVICE_INFO, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_str(h, NVS_KEY_SN_CONFIG, sn);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err == ESP_OK) {
        strncpy(g_dev_info.config_sn, sn, sizeof(g_dev_info.config_sn)-1);
        g_dev_info.config_sn[sizeof(g_dev_info.config_sn)-1] = '\0';
        strncpy(g_dev_info.device_sn, sn, sizeof(g_dev_info.device_sn)-1);
        g_dev_info.device_sn[sizeof(g_dev_info.device_sn)-1] = '\0';
        prvinfoflag = false;
        ESP_LOGW(TAG, "Da dat SN cau hinh: %s", sn);
    }
    return err;
}

// 保存 client_id
esp_err_t appDevinfoClientIdSet(const char *cid)
{
    if (!cid || !cid[0]) return ESP_ERR_INVALID_ARG;
    esp_err_t err = ensure_nvs_ready();
    if (err != ESP_OK) return err;
    nvs_handle_t h; err = nvs_open(NVS_NS_DEVICE_INFO, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_str(h, NVS_KEY_CLIENT_ID, cid);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err == ESP_OK) {
        strncpy(g_dev_info.client_id, cid, sizeof(g_dev_info.client_id)-1);
        g_dev_info.client_id[sizeof(g_dev_info.client_id)-1] = '\0';
    }
    return err;
}

// 擦除 SN 键
esp_err_t appDevinfoSnErase(void)
{
    esp_err_t err = ensure_nvs_ready();
    if (err != ESP_OK) return err;
    nvs_handle_t h;
    err = nvs_open(NVS_NS_DEVICE_INFO, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_erase_key(h, NVS_KEY_SN);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err == ESP_OK) {
        g_dev_info.device_sn[0] = '\0';
    }
    return err;
}

// 语言配置（保持原API，但改用NVS）
esp_err_t config_manager_init(void)
{
    return ensure_nvs_ready();
}

void config_language_info(uint8_t language)
{
    if (ensure_nvs_ready() != ESP_OK) return;
    nvs_handle_t h;
    fs_guard_take();
    if (nvs_open(NVS_NS_DEVICE_INFO, NVS_READWRITE, &h) != ESP_OK){
        fs_guard_give();
        return;
    }
    (void)nvs_set_u8(h, NVS_KEY_LANGUAGE, language);
    (void)nvs_commit(h);
    nvs_close(h);
    fs_guard_give();
}

uint8_t config_get_language()
{
    uint8_t lang = 0; // 默认语言
    if (ensure_nvs_ready() != ESP_OK) return lang;
    nvs_handle_t h;
    if (nvs_open(NVS_NS_DEVICE_INFO, NVS_READONLY, &h) != ESP_OK) return lang;
    uint8_t v; esp_err_t err = nvs_get_u8(h, NVS_KEY_LANGUAGE, &v);
    if (err == ESP_OK) lang = v;
    nvs_close(h);
    return lang;
}

// Nap NVS vao bien RAM va chot xem SN nao la SN thiet bi dung:
//   co SN cau hinh  -> dung SN cau hinh (de len g_dev_info.device_sn)
//   khong           -> dung SN goc
// Con truong hop ca hai deu trong thi main.c nap SN mac dinh bang
// appDevinfoSnSet(), ham do ghi ca NVS lan bien RAM nen SN dung = SN goc mac dinh.
int _init_device_info(void)
{
    esp_err_t rc = appDevinfoSnGet(&g_dev_info);
    if (rc != ESP_OK) {
        prvinfoflag = true;
        ESP_LOGW(TAG, "GetDevInfo failed: %s", esp_err_to_name(rc));
        return rc;
    }
    prvinfoflag = false;

    if (g_dev_info.config_sn[0]) {
        ESP_LOGI(TAG, "Dung SN cau hinh %s (SN goc %s)",
                 g_dev_info.config_sn, g_dev_info.device_sn);
        strncpy(g_dev_info.device_sn, g_dev_info.config_sn, sizeof(g_dev_info.device_sn)-1);
        g_dev_info.device_sn[sizeof(g_dev_info.device_sn)-1] = '\0';
    } else {
        ESP_LOGI(TAG, "Chua co SN cau hinh, dung SN goc %s", g_dev_info.device_sn);
    }
    return true;
}

// Nguon doc SN duy nhat cua firmware: tra thang bien RAM da duoc
// _init_device_info() nap tu NVS luc boot.
//
// LUON tra con tro hop le - chuoi rong khi thiet bi chua co SN, khong bao gio
// NULL. g_dev_info la static nen device_sn da la chuoi rong san. Truoc day ham
// tra NULL khi prvinfoflag=true (NVS chua co SN lan client_id), dung ngay tinh
// huong ma nhanh nap SN mac dinh o main.c can xu ly, khien no deref NULL truoc
// khi kip chay.
char *_get_device_sn(void)
{
    if (prvinfoflag == true)
        return NULL;
    return g_dev_info.device_sn;
}

int get_app_softerware_version(char version[32])
{
    bool sw_set = false;
    char sw_display[32] = {0};

    const esp_app_desc_t *desc = esp_app_get_description();
    if (!desc || version == NULL) {
        return -1;
    }

    const char *describe = desc->version;
    int commit_index = -1;
    
    // 尝试从预编译的 ADF 版本信息获取 commit index
    // 可以在编译时通过 -DADF_COMMIT_INDEX=xxxx 传入
#ifdef ADF_COMMIT_INDEX
    snprintf(sw_display, sizeof(sw_display), "ZL10SVWO00G%04d", ADF_COMMIT_INDEX);
    sw_set = true;
#endif
    
#ifdef SOFTWARE_VERSION
    if (!sw_set) {
        const char *macro_sw = SOFTWARE_VERSION;
        const size_t sw_prefix_len = sizeof("ZL10SVWO00G") - 1;
        if (macro_sw && macro_sw[0] && strncmp(macro_sw, "ZL10SVWO00G", sw_prefix_len) == 0) {
            snprintf(sw_display, sizeof(sw_display), "%s", macro_sw);
            sw_set = true;
        }
    }
#endif
    if (!sw_set && commit_index >= 0) {
        snprintf(sw_display, sizeof(sw_display), "ZL10SVWO00G%04d", commit_index);
        sw_set = true;
    }
    if (!sw_set && describe && describe[0]) {
        snprintf(sw_display, sizeof(sw_display), "%s", describe);
        sw_set = true;
    }
    if (!sw_set) {
        snprintf(sw_display, sizeof(sw_display), "UNKNOWN");
    }
    strcpy(version, sw_display);
    return 0;
}
