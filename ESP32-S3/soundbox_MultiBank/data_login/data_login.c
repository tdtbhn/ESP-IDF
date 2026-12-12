#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "cJSON.h"

#include "fs_guard.h"
#include "data_login.h"

static const char *TAG = "DATA_LOGIN";
#define DATA_LOGIN_OLD_WIFI_PATH   "/spiffs/config/config.txt"

#define DATA_LOGIN_DEFAULT_VOLUME  4
#define DATA_LOGIN_DEFAULT_REGION  "north"

Data_Login_t g_data_login;
static bool s_loaded = false;

static void data_login_set_defaults(Data_Login_t *d)
{
    memset(d, 0, sizeof(*d));
    d->volume = DATA_LOGIN_DEFAULT_VOLUME;
    snprintf(d->voiceRegion, sizeof(d->voiceRegion), "%s", DATA_LOGIN_DEFAULT_REGION);
    d->resetFactory = 0;
}

static esp_err_t data_login_write_file(const Data_Login_t *d)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(root, "ssid", d->ssid);
    cJSON_AddStringToObject(root, "password", d->password);
    cJSON_AddStringToObject(root, "deviceName", d->deviceName);
    cJSON_AddStringToObject(root, "deviceID", d->deviceID);
    cJSON_AddStringToObject(root, "token", d->token);
    cJSON_AddStringToObject(root, "appName", d->appName);
    cJSON_AddStringToObject(root, "AE_ID", d->AE_ID);
    cJSON_AddNumberToObject(root, "resetFactory", d->resetFactory);
    cJSON_AddStringToObject(root, "ri_platform", d->ri_platform);
    cJSON_AddStringToObject(root, "ri_application", d->ri_application);
    cJSON_AddStringToObject(root, "ipIoTStatic", d->ipIoTStatic);
    cJSON_AddStringToObject(root, "networkMode", d->networkMode);
    cJSON_AddStringToObject(root, "Model", d->Model);
    cJSON_AddStringToObject(root, "ModelDevice", d->ModelDevice);
    cJSON_AddStringToObject(root, "brandName", d->brandName);
    cJSON_AddStringToObject(root, "voiceVersion", d->voiceVersion);
    cJSON_AddNumberToObject(root, "volume", d->volume);
    cJSON_AddStringToObject(root, "voiceRegion", d->voiceRegion);
    cJSON_AddStringToObject(root, "end", "save");
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = ESP_FAIL;
    if (fs_guard_take_timeout(pdMS_TO_TICKS(2000))) {
        mkdir("/spiffs/config", 0775);
        FILE *f = fopen(DATA_LOGIN_JSON_PATH, "w");
        if (f) {
            fputs(json, f);
            fclose(f);
            err = ESP_OK;
            ESP_LOGI(TAG, "data_login saved to %s (ssid=%s deviceID=%s vol=%d region=%s rst=%d)",
                     DATA_LOGIN_JSON_PATH, d->ssid, d->deviceID, d->volume, d->voiceRegion, d->resetFactory);
        } else {
            ESP_LOGW(TAG, "Failed to open %s for write", DATA_LOGIN_JSON_PATH);
        }
        fs_guard_give();
    } else {
        ESP_LOGW(TAG, "fs_guard busy, skip saving data_login");
    }
    cJSON_free(json);
    return err;
}

static esp_err_t data_login_read_file(Data_Login_t *d)
{
    char buf[1024] = {0};

    fs_guard_take();
    FILE *f = fopen(DATA_LOGIN_JSON_PATH, "r");
    if (f) {
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        buf[n] = '\0';
        fclose(f);
    }
    fs_guard_give();
    if (buf[0] == '\0') {
        return ESP_ERR_NOT_FOUND;
    }

    cJSON *root = cJSON_Parse(buf);
    if (!root) {
        ESP_LOGW(TAG, "%s is not valid JSON", DATA_LOGIN_JSON_PATH);
        return ESP_FAIL;
    }

    cJSON *it;
    it = cJSON_GetObjectItem(root, "ssid");
    if (cJSON_IsString(it)) {
        snprintf(d->ssid, sizeof(d->ssid), "%s", it->valuestring);
    }
    it = cJSON_GetObjectItem(root, "password");
    if (cJSON_IsString(it)) {
        snprintf(d->password, sizeof(d->password), "%s", it->valuestring);
    }
    it = cJSON_GetObjectItem(root, "deviceName");
    if (cJSON_IsString(it)) {
        snprintf(d->deviceName, sizeof(d->deviceName), "%s", it->valuestring);
    }
    it = cJSON_GetObjectItem(root, "deviceID");
    if (cJSON_IsString(it)) {
        snprintf(d->deviceID, sizeof(d->deviceID), "%s", it->valuestring);
    }
    it = cJSON_GetObjectItem(root, "token");
    if (cJSON_IsString(it)) {
        snprintf(d->token, sizeof(d->token), "%s", it->valuestring);
    }
    it = cJSON_GetObjectItem(root, "appName");
    if (cJSON_IsString(it)) {
        snprintf(d->appName, sizeof(d->appName), "%s", it->valuestring);
    }
    it = cJSON_GetObjectItem(root, "AE_ID");
    if (cJSON_IsString(it)) {
        snprintf(d->AE_ID, sizeof(d->AE_ID), "%s", it->valuestring);
    }
    it = cJSON_GetObjectItem(root, "resetFactory");
    if (cJSON_IsNumber(it)) {
        d->resetFactory = it->valueint;
    } else {
        /* backward compat: older files stored this as "reset_factory" */
        it = cJSON_GetObjectItem(root, "reset_factory");
        if (cJSON_IsNumber(it)) {
            d->resetFactory = it->valueint;
        }
    }
    it = cJSON_GetObjectItem(root, "ri_platform");
    if (cJSON_IsString(it)) {
        snprintf(d->ri_platform, sizeof(d->ri_platform), "%s", it->valuestring);
    }
    it = cJSON_GetObjectItem(root, "ri_application");
    if (cJSON_IsString(it)) {
        snprintf(d->ri_application, sizeof(d->ri_application), "%s", it->valuestring);
    }
    it = cJSON_GetObjectItem(root, "ipIoTStatic");
    if (cJSON_IsString(it)) {
        snprintf(d->ipIoTStatic, sizeof(d->ipIoTStatic), "%s", it->valuestring);
    }
    it = cJSON_GetObjectItem(root, "networkMode");
    if (cJSON_IsString(it)) {
        snprintf(d->networkMode, sizeof(d->networkMode), "%s", it->valuestring);
    }
    it = cJSON_GetObjectItem(root, "Model");
    if (cJSON_IsString(it)) {
        snprintf(d->Model, sizeof(d->Model), "%s", it->valuestring);
    }
    it = cJSON_GetObjectItem(root, "ModelDevice");
    if (cJSON_IsString(it)) {
        snprintf(d->ModelDevice, sizeof(d->ModelDevice), "%s", it->valuestring);
    }
    it = cJSON_GetObjectItem(root, "brandName");
    if (cJSON_IsString(it)) {
        snprintf(d->brandName, sizeof(d->brandName), "%s", it->valuestring);
    }
    it = cJSON_GetObjectItem(root, "voiceVersion");
    if (cJSON_IsString(it)) {
        snprintf(d->voiceVersion, sizeof(d->voiceVersion), "%s", it->valuestring);
    }
    it = cJSON_GetObjectItem(root, "volume");
    if (cJSON_IsNumber(it)) {
        d->volume = it->valueint;
    }
    it = cJSON_GetObjectItem(root, "voiceRegion");
    if (cJSON_IsString(it) && it->valuestring[0]) {
        snprintf(d->voiceRegion, sizeof(d->voiceRegion), "%s", it->valuestring);
    } else {
        /* backward compat: older files stored this as "region" */
        it = cJSON_GetObjectItem(root, "region");
        if (cJSON_IsString(it) && it->valuestring[0]) {
            snprintf(d->voiceRegion, sizeof(d->voiceRegion), "%s", it->valuestring);
        }
    }
    /* "end" is a write-time "save" marker only; not validated on read */
    cJSON_Delete(root);
    return ESP_OK;
}

static bool data_login_migrate_old_wifi(Data_Login_t *d)
{
    char buf[256] = {0};

    fs_guard_take();
    FILE *f = fopen(DATA_LOGIN_OLD_WIFI_PATH, "r");
    if (f) {
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        buf[n] = '\0';
        fclose(f);
    }
    fs_guard_give();
    if (buf[0] == '\0') {
        return false;
    }

    bool migrated = false;
    cJSON *root = cJSON_Parse(buf);
    if (root) {
        cJSON *j_ssid = cJSON_GetObjectItem(root, "ssid");
        cJSON *j_pass = cJSON_GetObjectItem(root, "password");
        if (cJSON_IsString(j_ssid) && j_ssid->valuestring[0]) {
            snprintf(d->ssid, sizeof(d->ssid), "%s", j_ssid->valuestring);
            snprintf(d->password, sizeof(d->password), "%s",
                     cJSON_IsString(j_pass) ? j_pass->valuestring : "");
            migrated = true;
            ESP_LOGI(TAG, "Migrated WiFi credentials from %s (ssid=%s)",
                     DATA_LOGIN_OLD_WIFI_PATH, d->ssid);
        }
        cJSON_Delete(root);
    }

    // Xoa file cu de khong migrate lai lan sau
    fs_guard_take();
    unlink(DATA_LOGIN_OLD_WIFI_PATH);
    fs_guard_give();
    return migrated;
}

static void data_login_load_once(void)
{
    if (s_loaded) {
        return;
    }
    data_login_set_defaults(&g_data_login);
    if (data_login_read_file(&g_data_login) != ESP_OK) {
        if (data_login_migrate_old_wifi(&g_data_login)) {
            data_login_write_file(&g_data_login);
        }
    }
    s_loaded = true;
}

esp_err_t update_data_login(Data_Login_t *data)
{
    if (!data) {
        return ESP_ERR_INVALID_ARG;
    }
    data_login_load_once();
    if (data != &g_data_login) {
        g_data_login = *data;
    }
    return data_login_write_file(&g_data_login);
}

Data_Login_t *get_data_login(void)
{
    data_login_load_once();
    return &g_data_login;
}

esp_err_t save_volume_to_data_login(int volume)
{
    data_login_load_once();
    if (g_data_login.volume == volume) {
        return ESP_OK;
    }
    g_data_login.volume = volume;
    return data_login_write_file(&g_data_login);
}

esp_err_t save_region_to_data_login(const char *region)
{
    if (!region || !region[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    data_login_load_once();
    if (strcmp(g_data_login.voiceRegion, region) == 0) {
        return ESP_OK;
    }
    snprintf(g_data_login.voiceRegion, sizeof(g_data_login.voiceRegion), "%s", region);
    return data_login_write_file(&g_data_login);
}

int is_reset_factory_flag_set(void)
{
    data_login_load_once();
    return g_data_login.resetFactory;
}

esp_err_t set_reset_factory_flag(void)
{
    data_login_load_once();
    if (g_data_login.resetFactory == 1) {
        return ESP_OK;
    }
    g_data_login.resetFactory = 1;
    return data_login_write_file(&g_data_login);
}

esp_err_t clear_reset_factory_flag(void)
{
    data_login_load_once();
    if (g_data_login.resetFactory == 0) {
        return ESP_OK;
    }
    g_data_login.resetFactory = 0;
    return data_login_write_file(&g_data_login);
}


esp_err_t reset_factory(void)
{
    data_login_load_once();
    data_login_set_defaults(&g_data_login);
    g_data_login.resetFactory = 0;
    strncpy(g_data_login.brandName, "default", sizeof(g_data_login.brandName) - 1);
    strncpy(g_data_login.voiceVersion, "default", sizeof(g_data_login.voiceVersion) - 1);
    return data_login_write_file(&g_data_login);
}

esp_err_t wifi_ctrl_config_json_save(const char *ssid, const char *password)
{
    data_login_load_once();
    const char *new_ssid = ssid ? ssid : "";
    const char *new_pass = password ? password : "";
    if (strcmp(g_data_login.ssid, new_ssid) == 0 &&
        strcmp(g_data_login.password, new_pass) == 0) {
        return ESP_OK;
    }
    snprintf(g_data_login.ssid, sizeof(g_data_login.ssid), "%s", new_ssid);
    snprintf(g_data_login.password, sizeof(g_data_login.password), "%s", new_pass);
    return data_login_write_file(&g_data_login);
}

esp_err_t wifi_ctrl_config_json_load(char *ssid, size_t ssid_sz, char *password, size_t pass_sz)
{
    if (!ssid || ssid_sz == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    data_login_load_once();
    if (g_data_login.ssid[0] == '\0') {
        return ESP_ERR_NOT_FOUND;
    }
    snprintf(ssid, ssid_sz, "%s", g_data_login.ssid);
    if (password && pass_sz > 0) {
        snprintf(password, pass_sz, "%s", g_data_login.password);
    }
    return ESP_OK;
}


void print_data_login(void)
{
    data_login_load_once();
    ESP_LOGI(TAG, "ssid=%s \n volume=%d \n voiceRegion=%s \n resetFactory=%d",
             g_data_login.ssid, g_data_login.volume,
             g_data_login.voiceRegion, g_data_login.resetFactory);
    ESP_LOGI(TAG, "deviceID=%s deviceName=%s appName=%s brandName=%s voiceVersion=%s",
             g_data_login.deviceID, g_data_login.deviceName, g_data_login.appName,
             g_data_login.brandName, g_data_login.voiceVersion);
}
