#include "agent.h"
#include "config_bank.h"
#include "mqtt_ctrl.h"
#include "dev_info.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "audio_PlayMP3.h"
#include "audio_PlayMP3_Transaction.h"
#include "audio_player.h"
#include "transaction_log.h"
#include "transaction_handle.h"
#include "app_process.h"
#include "led_task.h"
#include "ota_handler.h"
#include "audio_Unzip.h"
#include "voice_update.h"
#include "esp_spiffs.h"
#include "esp_wifi.h"
#include "wifi_tcp.h"
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define TAG "AGENT"
#define AGENT_COMMISSION_RESET_STACK_SIZE (12 * 1024)
#define AGENT_LOCAL_REMOVE_ECHO_IGNORE_WINDOW_SEC 8
#define AGENT_MQTT_RESPONSE_PUBLISH_ATTEMPTS 2
#define AGENT_MQTT_RESPONSE_CONNECT_WAIT_MS 30000
#define AGENT_MQTT_RESPONSE_WAIT_STEP_MS 250
#define AGENT_BRAND_UPDATE_STACK_SIZE (8 * 1024)
#define AGENT_BRAND_DOWNLOAD_POLL_MS 300
/* Chi la watchdog: ket thuc binh thuong la callback cua Https_Download (bao
 * xong hoac bao bo cuoc), nen gia tri nay chi can lon hon truong hop xau nhat
 * cua downloader. File cau hinh bank tai qua Https_Download_WithResult() voi
 * HTTP_DOWNLOAD_TYPE_FILE (30 s timeout doc/lan, khong phai 90 s cua RES_OTA -
 * file nay chi vai chuc KB, khong phai firmware) nen xau nhat = 3 lan thu x
 * (5 s doi heap + 30 s timeout doc) + backoff (2+4 s) ~= 111 s. */
#define AGENT_BRAND_DOWNLOAD_TIMEOUT_MS 150000
#define AGENT_BRAND_DOWNLOAD_STABLE_POLLS 3
/* Neu downloader bao that bai (het luot thu rieng cua no trong http_download.c)
 * VA luc do thiet bi khong con IP (router mat dien/rut day WAN roi cap lai
 * trong vai chuc giay), dung vi ngay ket luan that bai: cho toi da nay xem
 * mang co tro lai khong roi tai lai TU DAU mot lan duy nhat. Qua moc nay ma
 * van mat mang, hoac tai lai van loi, moi thuc su bao that bai + reboot. */
#define AGENT_BANK_NET_RETRY_TIMEOUT_MS 90000
#define AGENT_BANK_NET_RETRY_POLL_MS    2000
/* updateVoice: worker chi cho tai xong roi goi VoiceUpdate_Startup(), phan nang
 * chay tren task rieng 8KB cua module nen 4KB o day la du. */
#define AGENT_VOICE_UPDATE_STACK_SIZE (4 * 1024)
#define AGENT_VOICE_DOWNLOAD_POLL_MS 300
#define AGENT_VOICE_DOWNLOAD_TIMEOUT_MS 120000
#define AGENT_VOICE_UNZIP_WAIT_MS 30000
/* Pending updateFirmware response marker: written just before the post-OTA
 * reboot, read back after MQTT registration completes, deleted once the
 * otaStatus response is published. Retries until publish succeeds. */
#define AGENT_FW_OTA_PENDING_FILE "/spiffs/fw_ota_resp.json"
#define AGENT_FW_OTA_RESPONSE_RETRY_MS 15000
/* Pending configBrandName response marker - cung co che nhu OTA o tren:
 * MQTT bi dung han ngay khi vao brand update worker (nhuong bang thong cho
 * tai voice_MSB.zip, xem prv_brand_update_worker) nen KHONG the publish
 * status ngay truoc esp_restart(); ghi ra file, gui lai sau khi MQTT ket noi
 * lai va dang ky xong o lan boot ke tiep. */
#define AGENT_BRAND_UPDATE_PENDING_FILE "/spiffs/brand_update_resp.json"
#define AGENT_BRAND_UPDATE_RESPONSE_RETRY_MS 15000

/* Buoc dang ky khong co response trong khoang nay -> gui lai */
#define AGENT_REG_STEP_TIMEOUT_US (10LL * 1000000LL)
static int64_t g_reg_step_deadline_us = 0;

static Agent_IotCtx_t g_agent_iot_ctx = {0};
static topic_mqtt g_topics = {0};
static Agent_LastCmd_t g_last_cmd = {0};
static Agent_LastCmd_t g_commission_reset_cmd = {0};
static volatile uint8_t g_commission_reset_in_progress = 0;
static volatile uint8_t g_local_remove_echo_pending = 0;
static unsigned long g_local_remove_echo_deadline = 0;

/* configBrandName: bank/voice package update state, snapshotted when the
 * command arrives so the async download-finalize worker (which outlives
 * the MQTT callback and the cJSON doc it was parsed from) has its own copy. */
typedef struct {
    char brandName[64];
    char voiceVersion[64];
    char zipPath[160];
    char url[256];   // luu lai de worker tai lai duoc neu mang mat giua chung
    long long expectedSize;
    Agent_LastCmd_t cmd;
} Agent_BrandUpdateCtx_t;

static Agent_BrandUpdateCtx_t g_brand_update_ctx = {0};
/* Dat = 1 NGAY khi lenh configBrandName bat dau tai goi voice; chi ve 0 khi
 * khong khoi dong duoc luong (tai/tao task loi) - con khi worker da chay thi
 * ca hai ket cuc deu ket thuc bang reboot. app_process doc co nay de khoa toan
 * bo phim bam trong suot qua trinh cap nhat. */
static volatile uint8_t g_brand_update_in_progress = 0;

/* Ket qua tai goi giong, do task nen cua Https_Download bao ve. Worker doi co
 * nay thay vi chi nhin kich thuoc file: khi server tra 500 hay het so lan thu,
 * downloader dung sau vai giay va worker phai biet ngay de bao loi + reboot,
 * khong nam cho het watchdog. */
typedef enum {
    AGENT_DL_PENDING = 0,
    AGENT_DL_DONE_OK,
    AGENT_DL_DONE_FAIL,
} agent_download_state_t;

static volatile agent_download_state_t g_brand_dl_state = AGENT_DL_PENDING;
static int Agent_ScheduleBrandUpdate(const BrandVoiceConfig *cfg, const char *url,
                                     const char *zipPath, long long expectedSize);
static void prv_brand_update_worker(void *param);

static void prv_brand_download_done_cb(const char *save_path, http_download_type_t type,
                                       bool success, void *user_ctx)
{
    (void)type;
    (void)user_ctx;
    g_brand_dl_state = success ? AGENT_DL_DONE_OK : AGENT_DL_DONE_FAIL;
    ESP_LOGI(TAG, "configBrandName: downloader finished (%s) for %s",
             success ? "ok" : "failed", save_path ? save_path : "<null>");
}

/* updateVoice: cap nhat le goi voice general. Snapshot lai giong luong brand vi
 * worker song lau hon callback MQTT va cJSON doc ma lenh duoc parse ra. */
typedef struct {
    char voiceVersion[AGENT_NAME_STR];
    long long expectedSize;
    Agent_LastCmd_t cmd;
} Agent_VoiceUpdateCtx_t;

static Agent_VoiceUpdateCtx_t g_voice_update_ctx = {0};
/* Chi de chan mot lenh updateVoice thu hai chen vao giua. KHONG dua vao
 * update_in_progress() cua app_process: luong nay chay ngam - khong den, khong
 * tieng, khong khoa phim - nen nguoi dung khong biet co gi dang chay. */
static volatile uint8_t g_voice_update_in_progress = 0;
static int Agent_ScheduleVoiceUpdate(const char *voiceVersion, long long expectedSize);
static void prv_voice_update_worker(void *param);
static int Agent_Send_VoiceUpdate_Response(const Agent_LastCmd_t *cmd, bool success, const char *error);

bool Agent_BankConfigInProgress(void)
{
    return g_brand_update_in_progress != 0;
}

/* updateFirmware: command metadata snapshotted when the OTA starts so the
 * result callback (running in the OTA task, after g_last_cmd may have been
 * overwritten by newer messages) can persist the pending response. */
static Agent_LastCmd_t g_fw_ota_cmd = {0};
static int Agent_SavePendingOtaResponse(const Agent_LastCmd_t *cmd, bool success, const char *error);
static int Agent_LoadPendingOtaResponse(Agent_LastCmd_t *cmd, bool *success, char *error, size_t error_size);
static int Agent_Send_UpdateFirmware_Ota_Response(const Agent_LastCmd_t *cmd, bool success, const char *errorCode);
static void Agent_TrySendPendingOtaResponse(void);
static void prv_fw_ota_result_cb(bool success, esp_err_t err);
static int Agent_SavePendingBrandUpdateResponse(const Agent_LastCmd_t *cmd, bool success);
static void Agent_TrySendPendingBrandUpdateResponse(void);

/**
 * @brief Get the price object
 *
 * @param json_payload
 * @param string output
 * @return length of outoput
 */
static int Get_Transaction(const char *json_payload, char *output, char *payload_trans, size_t output_size, size_t payload_trans_size);
/* Helper: send command/response envelopes built from PlatformMessenger helpers */
static int Agent_Send_Command_ContentInstance(const char *commandId, const char *name, const char *commandType, const char *recordId, const char *responseDataJson);
static int Agent_Send_PlaySpeaker_Response(const char *dataJson);
static int Agent_Send_Commission_ResponseWithCmd(const Agent_LastCmd_t *cmd, unsigned long timestamp);
static int Agent_Send_Commission_Response(unsigned long timestamp);
static int Agent_ScheduleCommissionReset(void);
static void prv_commission_reset_worker(void *param);
static void Agent_Mark_Local_Remove_Echo_Pending(void);
static int Agent_Should_Ignore_Local_Remove_Echo(const char *typeMessage, const char *cmd_commandId);
static int Agent_EnsureMqttConnected(uint32_t timeout_ms);
static int Agent_Publish_Command_Envelope(const char *envelope);

static void Agent_Mark_Local_Remove_Echo_Pending(void)
{
    unsigned long now = (unsigned long)time(NULL);

    g_local_remove_echo_pending = 1;
    g_local_remove_echo_deadline = now + AGENT_LOCAL_REMOVE_ECHO_IGNORE_WINDOW_SEC;
    ESP_LOGI(TAG,"Local remove echo ignore armed for %u second(s) (until=%lu)",
             (unsigned)AGENT_LOCAL_REMOVE_ECHO_IGNORE_WINDOW_SEC,
             g_local_remove_echo_deadline);
}

static int Agent_Should_Ignore_Local_Remove_Echo(const char *typeMessage, const char *cmd_commandId)
{
    unsigned long now;

    if (!g_local_remove_echo_pending) {
        return 0;
    }

    now = (unsigned long)time(NULL);
    if (now > g_local_remove_echo_deadline) {
        g_local_remove_echo_pending = 0;
        g_local_remove_echo_deadline = 0;
        ESP_LOGI(TAG, "Local remove echo ignore expired");
        return 0;
    }

    if (typeMessage &&
        strcmp(typeMessage, typeMessageCommissionRev) == 0 &&
        cmd_commandId &&
        strcmp(cmd_commandId, commandRemovePaymentSpeakerRev) == 0) {
        g_local_remove_echo_pending = 0;
        g_local_remove_echo_deadline = 0;
        ESP_LOGI(TAG, "Ignoring echoed commission removePaymentSpeaker from local factory reset publish");
        return 1;
    }

    return 0;
}

static const char *Agent_SafeStr(const char *s)
{
    return (s && s[0] != '\0') ? s : "";
}

static const char *Agent_JsonString(const cJSON *item)
{
    return (item && cJSON_IsString(item) && item->valuestring) ? item->valuestring : NULL;
}

static void Agent_AddJsonString(cJSON *obj, const char *name, const char *value)
{
    cJSON_AddStringToObject(obj, name, Agent_SafeStr(value));
}

static void Agent_CopyJsonString(const cJSON *obj, const char *name, char *dst, size_t dst_size)
{
    const char *value = Agent_JsonString(cJSON_GetObjectItemCaseSensitive((cJSON *)obj, name));

    if (!dst || dst_size == 0) {
        return;
    }

    dst[0] = '\0';
    if (value) {
        strncpy(dst, value, dst_size - 1);
        dst[dst_size - 1] = '\0';
    }
}

/*
 * updateVoice: boc thong tin goi voice general tu properties.
 *
 *   "data": {
 *       "BrandName": "VNPT",
 *       "VoiceGeneralVersion": "2",
 *       "Statement": { "Resource": "<url>", "FileName": "voice_VNPT.zip",
 *                      "Size": "12119", ... }
 *   }
 *
 * BrandName khong dung o day: goi voice general ap cho ca ba mien, khong phu
 * thuoc bank. Chap nhan them dang "VoiceVersion" va data la mang mot phan tu
 * cho tuong thich voi cac dang payload khac cua server.
 */
static void prv_get_voice_update_info(const cJSON *properties,
                                      const char **version,
                                      const char **url,
                                      const char **fileName,
                                      long long *size)
{
    const cJSON *data = properties ? cJSON_GetObjectItem((cJSON *)properties, "data") : NULL;
    const cJSON *stmt = NULL;
    const cJSON *j_url = NULL;
    const cJSON *j_size = NULL;

    if (data && cJSON_IsArray(data)) {
        data = cJSON_GetArrayItem((cJSON *)data, 0);
    }
    if (!data || !cJSON_IsObject(data)) {
        return;
    }

    *version = Agent_JsonString(cJSON_GetObjectItem((cJSON *)data, "VoiceGeneralVersion"));
    if (!*version) {
        *version = Agent_JsonString(cJSON_GetObjectItem((cJSON *)data, "VoiceVersion"));
    }

    stmt = cJSON_GetObjectItem((cJSON *)data, "Statement");
    if (!stmt || !cJSON_IsObject(stmt)) {
        stmt = data;
    }

    j_url = cJSON_GetObjectItem((cJSON *)stmt, "Resource");
    if (!j_url) j_url = cJSON_GetObjectItem((cJSON *)stmt, "url");
    *url = Agent_JsonString(j_url);

    *fileName = Agent_JsonString(cJSON_GetObjectItem((cJSON *)stmt, "FileName"));

    j_size = cJSON_GetObjectItem((cJSON *)stmt, "Size");
    if (!j_size) j_size = cJSON_GetObjectItem((cJSON *)stmt, "size");
    if (cJSON_IsNumber(j_size)) {
        *size = (long long)j_size->valuedouble;
    } else {
        const char *size_str = Agent_JsonString(j_size);
        if (size_str) *size = atoll(size_str);
    }
}

/*
 * Goi zip va thu muc giai nen ton tai cung luc tren SPIFFS, nen can khoang gap
 * doi kich thuoc goi. Het cho giua chung khong chi lam hong goi dang tai ma con
 * lam hong cac file voice dang duoc ghi de.
 * Khong biet kich thuoc (server khong gui Size) thi van cho chay.
 */
static bool prv_spiffs_has_room(long long needBytes)
{
    size_t total = 0;
    size_t used = 0;
    long long freeBytes;
    long long wantBytes;

    if (needBytes <= 0) {
        return true;
    }
    if (esp_spiffs_info(NULL, &total, &used) != ESP_OK) {
        return true;
    }

    freeBytes = (long long)total - (long long)used;
    wantBytes = needBytes * 2 + (64 * 1024);
    if (freeBytes < wantBytes) {
        ESP_LOGE(TAG, "updateVoice: not enough space, free=%lld need=%lld",
                 freeBytes, wantBytes);
        return false;
    }

    return true;
}

static int Agent_ExtractRqiFast(const char *payload, char *out, size_t out_size)
{
    if (!payload || !out || out_size == 0) {
        return -1;
    }

    const char *key = "\"rqi\"";
    const char *p = strstr(payload, key);
    if (!p) {
        return -2;
    }

    p = strchr(p + strlen(key), ':');
    if (!p) {
        return -3;
    }
    p++;

    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }

    if (*p != '"') {
        return -4;
    }
    p++;

    size_t idx = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && *(p + 1) != '\0') {
            p++;
        }

        if (idx + 1 >= out_size) {
            return -5;
        }

        out[idx++] = *p++;
    }

    if (*p != '"' || idx == 0) {
        return -6;
    }

    out[idx] = '\0';
    return 0;
}

int Agent_BuildOneM2MAck(const char *payload, char *output, size_t output_size)
{
    if (!payload || !output || output_size == 0) {
        return -1;
    }

    char incoming_rqi[MAX_STRING_LENGTH] = {0};
    if (Agent_ExtractRqiFast(payload, incoming_rqi, sizeof(incoming_rqi)) == 0) {
        return PlatformMessenger_Build_Response_To_Platform_Ack(incoming_rqi, output, output_size);
    }

    cJSON *root = cJSON_Parse(payload);
    if (!root) {
        return -2;
    }

    cJSON *rqi_item = cJSON_GetObjectItem(root, "rqi");
    const char *incoming_rqi_json = Agent_JsonString(rqi_item);

    if (!incoming_rqi_json || incoming_rqi_json[0] == '\0') {
        cJSON_Delete(root);
        return -3;
    }

    int ret = PlatformMessenger_Build_Response_To_Platform_Ack(incoming_rqi_json, output, output_size);
    cJSON_Delete(root);
    return ret;
}

/* Build a generic oneM2M ack (rsc:2000) for an inbound Sub_req/Sub_Resp message and
 * publish it to Pub_Resp ("Device -> CSE response to command"). */
static void Agent_SendNotificationAck(const char *payload)
{
    char ack[JSON_BUFFER_SIZE] = {0};
    if (Agent_BuildOneM2MAck(payload, ack, sizeof(ack)) < 0) {
        ESP_LOGE(TAG, "Agent_SendNotificationAck: failed to build ack");
        return;
    }

    if (g_topics.Pub_Resp[0] == '\0') {
        ESP_LOGE(TAG, "Agent_SendNotificationAck: Pub_Resp topic not configured");
        return;
    }

    if (my_mqtt_pub(g_topics.Pub_Resp, ack) < 0) {
        ESP_LOGE(TAG, "Agent_SendNotificationAck: publish failed topic=%s", g_topics.Pub_Resp);
    }
}

static int Agent_HandleMatchedNotification(const cJSON *m2m_sgn)
{
    if (!m2m_sgn || !cJSON_IsObject(m2m_sgn)) {
        return 0;
    }

    const cJSON *nev = cJSON_GetObjectItemCaseSensitive(m2m_sgn, "nev");
    const cJSON *rep = (nev && cJSON_IsObject(nev)) ? cJSON_GetObjectItemCaseSensitive(nev, "rep") : NULL;
    const cJSON *m2m_cin = (rep && cJSON_IsObject(rep)) ? cJSON_GetObjectItemCaseSensitive(rep, "m2m:cin") : NULL;
    const cJSON *con = (m2m_cin && cJSON_IsObject(m2m_cin)) ? cJSON_GetObjectItemCaseSensitive(m2m_cin, "con") : NULL;

    if (!con || !cJSON_IsString(con) || Agent_JsonString(con) == NULL) {
        // ESP_LOGI(TAG, "Received matched notification (sur=%s) without con", sur_value ? sur_value : "<null>");
        return 1;
    }

    const char *con_data = Agent_JsonString(con);
    // ESP_LOGI(TAG, "con : %s", con_data);

    if (!con_data || con_data[0] == '\0') {
        ESP_LOGI(TAG, "Agent_HandleMatchedNotification: empty con payload");
        return 1;
    }

    /* Parse the nested command document (con) inline and populate g_last_cmd */
    cJSON *doc_cmd = cJSON_Parse(con_data);
    if (!doc_cmd) {
        ESP_LOGI(TAG, "Agent_HandleMatchedNotification: failed to parse con JSON");
        return 1;
    }

    cJSON *type = cJSON_GetObjectItem(doc_cmd, "type");
    cJSON *accessToken = cJSON_GetObjectItem(doc_cmd, "accessToken");

    if(type)
    {
        ESP_LOGI(TAG, "type : %s", Agent_JsonString(type));
    }

    if(accessToken && accessToken->valuestring)
    {
        ESP_LOGI(TAG, "accessToken : %s", accessToken->valuestring);
    }

    if(type && accessToken && accessToken->valuestring && (type->valueint == 3))
    {
        
        PlayMP3File(NO26); // 
        ESP_LOGI(TAG, "Received accessToken update, saving to config");
        size_t token_len = strlen(accessToken->valuestring);
        ESP_LOGI(TAG, "accessToken length: %u", (unsigned)token_len);
        get_data_login();
        strncpy(g_data_login.token, accessToken->valuestring, sizeof(g_data_login.token) - 1);
        g_data_login.token[sizeof(g_data_login.token) - 1] = '\0';
        if (update_data_login(&g_data_login) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to save wifi credentials to dataLogin");
        }
        else {
            ESP_LOGI(TAG, "Save new accessToken to data login");
        }
        vTaskDelay(pdMS_TO_TICKS(5000));
        PlayMP3File(NO27);
        vTaskDelay(pdMS_TO_TICKS(5000));
        cJSON_Delete(doc_cmd);
        esp_restart();
        return 1;
    }

    char cmd_recordId[MAX_STRING_LENGTH] = {0};
    const cJSON *j_recordId = cJSON_GetObjectItemCaseSensitive(doc_cmd, "recordId");
    if (j_recordId && cJSON_IsString(j_recordId) && j_recordId->valuestring) {
        strncpy(cmd_recordId, j_recordId->valuestring, sizeof(cmd_recordId) - 1);
    }

    const cJSON *data = cJSON_GetObjectItemCaseSensitive(doc_cmd, "data");
    cJSON *cmd_doc = NULL;
    int cmd_doc_owned = 0;
    if (data) {
        if (cJSON_IsString(data) && data->valuestring && data->valuestring[0] != '\0') {
            cmd_doc = cJSON_Parse(data->valuestring);
            if (cmd_doc) cmd_doc_owned = 1;
        } else if (cJSON_IsObject(data)) {
            cmd_doc = (cJSON *)data;
        }
    }

    if (!cmd_doc) {
        ESP_LOGI(TAG, "Agent_HandleMatchedNotification: no nested command document found");
        cJSON_Delete(doc_cmd);
        return 1;
    }

    const char *typeMessage = Agent_JsonString(cJSON_GetObjectItemCaseSensitive(cmd_doc, "typeMessage"));
    const cJSON *dataMessage = cJSON_GetObjectItemCaseSensitive(cmd_doc, "dataMessage");
    const cJSON *properties = dataMessage ? cJSON_GetObjectItemCaseSensitive(dataMessage, "properties") : NULL;
    const char *cmd_commandId = Agent_JsonString(properties ? cJSON_GetObjectItemCaseSensitive(properties, "command") : NULL);
    const char *cmd_name = Agent_JsonString(cJSON_GetObjectItemCaseSensitive(doc_cmd, "name"));
    const char *cmd_commandType = Agent_JsonString(cJSON_GetObjectItemCaseSensitive(doc_cmd, "commandType"));

    ESP_LOGI(TAG, "typeMessage=%s command=%s recordId=%s data_type=%s cmd_doc_owned=%d",
             typeMessage ? typeMessage : "<null>",
             cmd_commandId ? cmd_commandId : "<null>",
             cmd_recordId[0] ? cmd_recordId : "<null>",
             data ? (cJSON_IsString(data) ? "string" : (cJSON_IsObject(data) ? "object" : "other")) : "none",
             cmd_doc_owned);

    /* Populate g_last_cmd for ACK/response builders */
    strncpy(g_last_cmd.raw_con, con_data, sizeof(g_last_cmd.raw_con) - 1);
    g_last_cmd.raw_con[sizeof(g_last_cmd.raw_con) - 1] = '\0';

    if (typeMessage) {
        strncpy(g_last_cmd.typeMessage, typeMessage, sizeof(g_last_cmd.typeMessage) - 1);
        g_last_cmd.typeMessage[sizeof(g_last_cmd.typeMessage) - 1] = '\0';
    } else {
        g_last_cmd.typeMessage[0] = '\0';
    }

    if (cmd_commandId) {
        strncpy(g_last_cmd.commandId, cmd_commandId, sizeof(g_last_cmd.commandId) - 1);
        g_last_cmd.commandId[sizeof(g_last_cmd.commandId) - 1] = '\0';
    } else {
        g_last_cmd.commandId[0] = '\0';
    }

    if (cmd_name) {
        strncpy(g_last_cmd.name, cmd_name, sizeof(g_last_cmd.name) - 1);
        g_last_cmd.name[sizeof(g_last_cmd.name) - 1] = '\0';
    } else {
        g_last_cmd.name[0] = '\0';
    }

    if (cmd_commandType) {
        strncpy(g_last_cmd.commandType, cmd_commandType, sizeof(g_last_cmd.commandType) - 1);
        g_last_cmd.commandType[sizeof(g_last_cmd.commandType) - 1] = '\0';
    } else {
        g_last_cmd.commandType[0] = '\0';
    }

    if (cmd_recordId[0]) {
        strncpy(g_last_cmd.recordId, cmd_recordId, sizeof(g_last_cmd.recordId) - 1);
        g_last_cmd.recordId[sizeof(g_last_cmd.recordId) - 1] = '\0';
    } else {
        g_last_cmd.recordId[0] = '\0';
    }

    if (Agent_Should_Ignore_Local_Remove_Echo(typeMessage, cmd_commandId)) {
        if (cmd_doc_owned) {
            cJSON_Delete(cmd_doc);
        }
        cJSON_Delete(doc_cmd);
        return 1;
    }

    if (typeMessage && strcmp(typeMessageControlRev, typeMessage) == 0) {
        /* CONTROL */
        if (cmd_commandId && strcmp(cmd_commandId, commandPlaySpeakerRev) == 0) {
            ESP_LOGI(TAG, "playSpeaker");

            {
                char price_buf[64] = {0};
                char payload_trans[1024] = {0};
                const char *json_src = con_data ? con_data : g_last_cmd.raw_con;
                int ret = Get_Transaction(json_src ? json_src : "", price_buf, payload_trans, sizeof(price_buf), sizeof(payload_trans));
                /* Mirror legacy behavior: send response immediately (echo data) then persist */
                
                // ESP_LOGI(TAG, "payload trans: %s", payload_trans);
                int64_t amount_value =  atoll(price_buf);
                /* SRS Tingpay_FW03/FW05: thong bao bien dong so du co uu tien cao
                 * nhat - cat ngay tieng dang phat va tat che do nghe lai lich su.
                 * Ban tin duoc XEP HANG chu khong phat tai cho: nhieu giao dich ve
                 * lien tiep se phat lan luot, khong de len nhau, va process_task
                 * khong bi block ~6s cho doc xong so tien. */
                app_process_history_abort();
                Audio_EnqueueTransaction((uint64_t)amount_value);
                Agent_Send_PlaySpeaker_Response(payload_trans);
                if (ret > 0)
                {
                    ESP_LOGI(TAG, "TranferAmount: %s", price_buf);
                    cJSON *txn_json = cJSON_Parse(payload_trans);
                    if (txn_json) {
                        /* Transfer payloads may carry requestId instead of
                         * id; mirror it so history sync can match records. */
                        if (!cJSON_GetObjectItemCaseSensitive(txn_json, "id")) {
                            const cJSON *req = cJSON_GetObjectItemCaseSensitive(txn_json, "requestId");
                            if (cJSON_IsString(req) && req->valuestring) {
                                cJSON_AddStringToObject(txn_json, "id", req->valuestring);
                            }
                        }
                        /* transferAmount may arrive as a string; the buffer
                         * API only accepts a JSON number. */
                        cJSON *j_amount = cJSON_GetObjectItemCaseSensitive(txn_json, "transferAmount");
                        if (!cJSON_IsNumber(j_amount)) {
                            if (j_amount) cJSON_DeleteItemFromObjectCaseSensitive(txn_json, "transferAmount");
                            cJSON_AddNumberToObject(txn_json, "transferAmount", (double)amount_value);
                        }
                        /* sync=1: this transaction was already announced via
                         * PlayMP3_Transaction() above. */
                        if (push_transactionsTobuffer(txn_json, 1) != 0) {
                            ESP_LOGW(TAG, "playSpeaker: failed to push transaction to history buffer");
                        }
                        cJSON_Delete(txn_json);
                    }
                }
                else if (ret == 0)
                {
                    ESP_LOGI(TAG, "No transferAmount found in message");
                } 
                else 
                {
                    ESP_LOGE(TAG, "Get_Transaction failed, ret=%d", ret);
                }
            }

        } else if (cmd_commandId && (strcmp(cmd_commandId, commandPlayTransactionHistory) == 0 || strcmp(cmd_commandId, "transactionsHistory") == 0)) {
            ESP_LOGI(TAG, "control -> transactionHistory");

            /* Save incoming transactions payload into transaction file.
             * Support either an array in properties->data or a single object.
             */
            if (properties) {
                cJSON *dataArr = cJSON_GetObjectItemCaseSensitive(properties, "data");
                if (dataArr) {
                    if (cJSON_IsArray(dataArr)) {
                        int arraySize = cJSON_GetArraySize(dataArr);
                        ESP_LOGI(TAG, "Received transactions array, size=%d", arraySize);
                        /* Send a response echoing the received array */
                        {
                            char *arr_str = cJSON_PrintUnformatted(dataArr);
                            if (arr_str) { Agent_Send_PlaySpeaker_Response(arr_str); cJSON_free(arr_str); }
                        }
                        /* Iterate from last to first so newest ends up at index 0 */
                        for (int i = arraySize - 1; i >= 0; i--) {
                            cJSON *item = cJSON_GetArrayItem(dataArr, i);
                            if (item && cJSON_IsObject(item)) {
                                char *item_str = cJSON_PrintUnformatted(item);
                                if (item_str) {
                                    // Add_New_Transaction(item_str);
                                    ESP_LOGI(TAG, "Saved transaction to file");
                                    cJSON_free(item_str);
                                }
                            }
                        }
                    } else if (cJSON_IsObject(dataArr)) {
                        /* data may contain a nested array under key "transactions" */
                        cJSON *nested = cJSON_GetObjectItemCaseSensitive(dataArr, "transactions");
                        if (nested && cJSON_IsArray(nested)) {
                            int arraySize = cJSON_GetArraySize(nested);
                            ESP_LOGI(TAG, "Received nested transactions array, size=%d", arraySize);
                            /* send response once with nested array */
                            {
                                char *nested_str = cJSON_PrintUnformatted(nested);
                                if (nested_str) { Agent_Send_PlaySpeaker_Response(nested_str); cJSON_free(nested_str); }
                            }
                            for (int i = arraySize - 1; i >= 0; i--) {
                                cJSON *item = cJSON_GetArrayItem(nested, i);
                                if (item && cJSON_IsObject(item)) {
                                    char *item_str = cJSON_PrintUnformatted(item);
                                    if (item_str) {
                                        // Add_New_Transaction(item_str);
                                        ESP_LOGI(TAG, "Saved transaction to file");
                                        cJSON_free(item_str);
                                    }
                                }
                            }
                        } else {
                            /* treat data as single transaction object */
                            char *data_str = cJSON_PrintUnformatted(dataArr);
                            if (data_str) {
                                Agent_Send_PlaySpeaker_Response(data_str);
                                cJSON_free(data_str);
                            }
                        }
                    } else {
                        ESP_LOGI(TAG, "control -> transactionHistory -> data not object/array");
                    }
                } else {
                    ESP_LOGI(TAG, "control -> transactionHistory -> no data in properties");
                }
            } else {
                ESP_LOGI(TAG, "control -> transactionHistory -> no properties in dataMessage");
            }
        } else {
            ESP_LOGI(TAG, "control -> unknown command %s", cmd_commandId ? cmd_commandId : "<null>");
        }
    } else if (typeMessage && strcmp(typeMessage, "getData") == 0) {
        /* Handle getData responses (e.g. transactionsHistory) */
        if (cmd_commandId && (strcmp(cmd_commandId, "transactionsHistory") == 0 || strcmp(cmd_commandId, commandPlayTransactionHistory) == 0)) {
            ESP_LOGI(TAG, "getData -> transactionsHistory");

            /* Save incoming transactions payload into transaction file.
             * Reuse same logic as control->transactionHistory
             */
            if (properties) {
                cJSON *dataArr = cJSON_GetObjectItemCaseSensitive(properties, "data");
                if (dataArr) {
                    if (cJSON_IsArray(dataArr)) {
                        int arraySize = cJSON_GetArraySize(dataArr);
                        ESP_LOGI(TAG, "Received transactions array, size=%d", arraySize);
                        for (int i = arraySize - 1; i >= 0; i--) {
                            cJSON *item = cJSON_GetArrayItem(dataArr, i);
                            if (item && cJSON_IsObject(item)) {
                                char *item_str = cJSON_PrintUnformatted(item);
                                if (item_str) {
                                    // Add_New_Transaction(item_str);
                                    ESP_LOGI(TAG, "Saved transaction to file");
                                    cJSON_free(item_str);
                                }
                            }
                        }
                    } else if (cJSON_IsObject(dataArr)) {
                        cJSON *nested = cJSON_GetObjectItemCaseSensitive(dataArr, "transactions");
                        if (nested && cJSON_IsArray(nested)) {
                            int arraySize = cJSON_GetArraySize(nested);
                            ESP_LOGI(TAG, "Received nested transactions array, size=%d", arraySize);
                            for (int i = arraySize - 1; i >= 0; i--) {
                                cJSON *item = cJSON_GetArrayItem(nested, i);
                                if (item && cJSON_IsObject(item)) {
                                    char *item_str = cJSON_PrintUnformatted(item);
                                    if (item_str) {
                                        // Add_New_Transaction(item_str);
                                        ESP_LOGI(TAG, "Saved transaction to file");
                                        cJSON_free(item_str);
                                    }
                                }
                            }
                        } else {
                            char *data_str = cJSON_PrintUnformatted(dataArr);
                            if (data_str) {
                                // Add_New_Transaction(data_str);
                                ESP_LOGI(TAG, "Saved single transaction to file");
                                cJSON_free(data_str);
                            }
                        }
                    } else {
                        ESP_LOGI(TAG, "getData -> data not object/array");
                    }
                } else {
                    ESP_LOGI(TAG, "getData -> no data in properties");
                }
            } else {
                ESP_LOGI(TAG, "getData -> no properties in dataMessage");
            }
        } else {
            ESP_LOGI(TAG, "getData -> unknown command %s", cmd_commandId ? cmd_commandId : "<null>");
        }
    } 
    else if (typeMessage && strcmp(typeMessageCommissionRev, typeMessage) == 0) {
        /* COMMISSION */
        if (cmd_commandId && strcmp(cmd_commandId, commandRemovePaymentSpeakerRev) == 0) {
            ESP_LOGI(TAG, "commission -> removePaymentSpeaker");
            PlayMP3File("No49.mp3");
            int schedule_ret = Agent_ScheduleCommissionReset();
            if (schedule_ret == 0) {
                ESP_LOGI(TAG, "commission -> reset worker scheduled");
            } else if (schedule_ret > 0) {
                ESP_LOGW(TAG, "commission -> reset already in progress");
            } else {
                ESP_LOGE(TAG, "commission -> failed to schedule reset worker (%d)", schedule_ret);
            }
        } else {
            ESP_LOGI(TAG, "commission -> unknown command %s", cmd_commandId ? cmd_commandId : "<null>");
        }

    }
    else if (typeMessage && strcmp(typeMessageUpdateFirmwareRev, typeMessage) == 0) {
        /* OTA firmware update request: hand the URL to ota_handler, which
         * attaches the uid/apikey auth headers, streams the image into the
         * passive app slot via esp_https_ota and reboots on success. */
        const cJSON *ota_data = properties ? cJSON_GetObjectItem(properties, "data") : NULL;
        if (ota_data && cJSON_IsArray(ota_data)) {
            ota_data = cJSON_GetArrayItem(ota_data, 0);
        }

        /* URL/size live in data.Statement (same shape as configBrandName);
         * fall back to flat data.Resource/url for older payloads. */
        const cJSON *ota_stmt = ota_data ? cJSON_GetObjectItem(ota_data, "Statement") : NULL;
        if (!ota_stmt || !cJSON_IsObject(ota_stmt)) {
            ota_stmt = ota_data;
        }

        const char *ota_url = NULL;
        const char *ota_file = NULL;
        long long ota_size = -1;
        if (ota_stmt && cJSON_IsObject(ota_stmt)) {
            const cJSON *j_url = cJSON_GetObjectItem(ota_stmt, "Resource");
            if (!j_url) j_url = cJSON_GetObjectItem(ota_stmt, "url");
            ota_url = Agent_JsonString(j_url);

            ota_file = Agent_JsonString(cJSON_GetObjectItem(ota_stmt, "FileName"));

            const cJSON *j_size = cJSON_GetObjectItem(ota_stmt, "Size");
            if (!j_size) j_size = cJSON_GetObjectItem(ota_stmt, "size");
            if (cJSON_IsNumber(j_size)) {
                ota_size = (long long)j_size->valuedouble;
            } else {
                const char *size_str = Agent_JsonString(j_size);
                if (size_str) ota_size = atoll(size_str);
            }
        }

        ESP_LOGI(TAG, "updateFirmware -> url=%s file=%s size=%lld",
                 ota_url ? ota_url : "<null>", ota_file ? ota_file : "<null>", ota_size);

        if (!ota_url || ota_url[0] == '\0') {
            ESP_LOGE(TAG, "updateFirmware: missing firmware URL, ignoring command");
            if (Agent_Send_UpdateFirmware_Ota_Response(&g_last_cmd, false, "missing firmware URL") != 0) {
                ESP_LOGW(TAG, "updateFirmware: failed to publish otaStatus=failed response");
            }
        } else {
            /* Snapshot the command metadata and register the result hook
             * BEFORE starting: the OTA task ends in esp_restart() on both
             * outcomes, so the response must be persisted from the callback
             * and published after the reboot + re-registration. */
            memcpy(&g_fw_ota_cmd, &g_last_cmd, sizeof(g_fw_ota_cmd));
            OTA_Https_SetResultCallback(prv_fw_ota_result_cb);

            esp_err_t ota_ret = OTA_Https_Start(ota_url, NULL, OTA_HANDLER_DEFAULT_TIMEOUT_MS);
            if (ota_ret != ESP_OK) {
                ESP_LOGE(TAG, "updateFirmware: failed to start OTA (%s)", esp_err_to_name(ota_ret));
                memset(&g_fw_ota_cmd, 0, sizeof(g_fw_ota_cmd));
                /* No reboot happens when the OTA never started, so the
                 * failure response can go out immediately over MQTT. */
                if (Agent_Send_UpdateFirmware_Ota_Response(&g_last_cmd, false, esp_err_to_name(ota_ret)) != 0) {
                    ESP_LOGW(TAG, "updateFirmware: failed to publish otaStatus=failed response");
                }
            }
        }
    }
    else if (typeMessage && strcmp(typeMessageSetBrandNameBankRev, typeMessage) == 0) {
        /* Bank/voice config update: download the package to SPIFFS, then once
         * fully downloaded persist brandName/voiceVersion and reboot. */
        BrandVoiceConfig cfg = Get_Config_From_Cmd(cmd_doc);

        const cJSON *bank_data = properties ? cJSON_GetObjectItem(properties, "data") : NULL;
        const cJSON *statement = bank_data ? cJSON_GetObjectItem(bank_data, "Statement") : NULL;
        const char *bank_url = statement ? Agent_JsonString(cJSON_GetObjectItem(statement, "Resource")) : NULL;
        const char *bank_size_str = statement ? Agent_JsonString(cJSON_GetObjectItem(statement, "Size")) : NULL;
        long long bank_size = bank_size_str ? atoll(bank_size_str) : -1;

        ESP_LOGI(TAG, "configBrandName -> brandName=%s voiceVersion=%s url=%s size=%lld",
                 cfg.brandName ? cfg.brandName : "<null>",
                 cfg.voiceVersion ? cfg.voiceVersion : "<null>",
                 bank_url ? bank_url : "<null>", bank_size);

        if (!cfg.brandName || cfg.brandName[0] == '\0' || !bank_url || bank_url[0] == '\0') {
            ESP_LOGE(TAG, "configBrandName: missing brandName or download URL, ignoring command");
        } else if (g_brand_update_in_progress) {
            ESP_LOGW(TAG, "configBrandName: an update is already in progress, ignoring new request");
        } else {
            char zip_path[160];
            snprintf(zip_path, sizeof(zip_path), "%s/voice_%s.zip", CUSTOMER_DEFAULT_PATH, cfg.brandName);

            /* Bat co TRUOC khi tai: phim phai bi khoa ngay tu byte dau tien cua
             * goi giong, khong doi den luc worker chay (Https_Download_ZipFile
             * tra ve ngay, viec tai chay o task nen). */
            g_brand_update_in_progress = 1;
            g_brand_dl_state = AGENT_DL_PENDING;

            /* Https_Download_WithResult() attaches the "uid"/"apikey" auth
             * headers (crt_seretkey_from_uid + crt_APIKey) for this request,
             * and calls back into prv_brand_download_done_cb() when it ends.
             * Goi thang ham nay (thay vi wrapper Https_Download_ZipFileWithResult)
             * de dung HTTP_DOWNLOAD_TYPE_FILE - file cau hinh bank chi vai chuc
             * KB, dung timeout nho (HTTP_DOWNLOAD_DEFAULT_TIMEOUT_MS=30s/lan thay
             * vi HTTP_DOWNLOAD_RES_OTA_TIMEOUT_MS=90s/lan cua firmware OTA) de
             * khong phai cho toi 3 x 90s ~= 5 phut moi bo cuoc khi mang ngung
             * giua chung (xem AGENT_BRAND_DOWNLOAD_TIMEOUT_MS). zip_path o day
             * da la duong dan day du nen khong can logic tu dong doi ten cua
             * wrapper. */
            int dl_ret = Https_Download_WithResult(bank_url, zip_path, HTTP_DOWNLOAD_TYPE_FILE,
                                                    prv_brand_download_done_cb, NULL);
            if (dl_ret != 0) {
                g_brand_update_in_progress = 0;
                ESP_LOGE(TAG, "configBrandName: failed to start download, ret=%d", dl_ret);
            } else {
                int sched_ret = Agent_ScheduleBrandUpdate(&cfg, bank_url, zip_path, bank_size);
                if (sched_ret != 0) {
                    g_brand_update_in_progress = 0;
                    ESP_LOGE(TAG, "configBrandName: failed to schedule finalize worker, ret=%d", sched_ret);
                }
            }
        }
    }
    else if (typeMessage && strcmp(typeMessageUpdateVoice, typeMessage) == 0) {
        /* Cap nhat goi voice general: tai ve PATH_VOICE_UPDATE_ZIP roi va le
         * tung file .mp3 bang module update_vocie.
         *
         * Chay NGAM hoan toan: khong led_task_post, khong PlayMP3File, khong
         * khoa phim va khong reboot - nguoi dung khong duoc biet co gi dang
         * chay. Khac han luong configBrandName ngay tren. */
        const char *voice_version = NULL;
        const char *voice_url = NULL;
        const char *voice_file = NULL;
        long long voice_size = -1;

        prv_get_voice_update_info(properties, &voice_version, &voice_url,
                                  &voice_file, &voice_size);

        ESP_LOGI(TAG, "updateVoice -> voiceGeneralVersion=%s file=%s size=%lld url=%s",
                 voice_version ? voice_version : "<null>",
                 voice_file ? voice_file : "<null>", voice_size,
                 voice_url ? voice_url : "<null>");

        if (!voice_url || voice_url[0] == '\0') {
            ESP_LOGE(TAG, "updateVoice: missing download URL, ignoring command");
            Agent_Send_VoiceUpdate_Response(&g_last_cmd, false, "missing url");
        } else if (g_voice_update_in_progress) {
            ESP_LOGW(TAG, "updateVoice: a voice update is already running, ignoring");
        } else if (Agent_BankConfigInProgress() || OTA_Https_IsRunning()) {
            /* Ca hai luong kia ket thuc bang esp_restart(): chen goi voice vao
             * giua thi hoac mat goi, hoac hong file dang ghi xuong SPIFFS. */
            ESP_LOGW(TAG, "updateVoice: firmware/bank update in progress, rejecting");
            Agent_Send_VoiceUpdate_Response(&g_last_cmd, false, "device busy");
        } else if (!prv_spiffs_has_room(voice_size)) {
            Agent_Send_VoiceUpdate_Response(&g_last_cmd, false, "not enough space");
        } else {
            g_voice_update_in_progress = 1;

            /* Bo goi rac cua lan truoc: worker cho "file xuat hien" nen mot file
             * cu con sot lai se bi nham la goi vua tai xong. */
            remove(PATH_VOICE_UPDATE_ZIP);

            /* Https_Download_ZipFile() tu gan header uid/apikey; duong dan co
             * '/' va '.' nen duoc dung nguyen, khong bi coi la ma bank. */
            int dl_ret = Https_Download_ZipFile(voice_url, PATH_VOICE_UPDATE_ZIP);
            if (dl_ret != 0) {
                g_voice_update_in_progress = 0;
                ESP_LOGE(TAG, "updateVoice: failed to start download, ret=%d", dl_ret);
                Agent_Send_VoiceUpdate_Response(&g_last_cmd, false, "download start failed");
            } else if (Agent_ScheduleVoiceUpdate(voice_version, voice_size) != 0) {
                g_voice_update_in_progress = 0;
                Agent_Send_VoiceUpdate_Response(&g_last_cmd, false, "worker start failed");
            }
        }
    }
    else
    {
        ESP_LOGI(TAG, "unknown typeMessage %s", typeMessage ? typeMessage : "<null>");
    }

    if (cmd_doc_owned && cmd_doc) cJSON_Delete(cmd_doc);
    cJSON_Delete(doc_cmd);

    return 1;
}

/* Helper: build JSON via a builder callback, log and publish to MQTT */
static int Agent_BuildAndEnqueueWithTrace(int (*builder)(char *output, size_t output_size),
                                          const char *topic,
                                          const char *log_text)
{
    if (!builder || !topic) {
        return -1;
    }

    char json[JSON_BUFFER_SIZE] = {0};
    int preview_ret = builder(json, sizeof(json));
    if (preview_ret < 0) {
        ESP_LOGE(TAG, "Failed to build MQTT payload before enqueue, ret=%d", preview_ret);
        return preview_ret;
    }

    // ESP_LOGI(TAG, "[MQTT-TX] topic=%s payload=%s", topic, json);
    if (log_text) {
        ESP_LOGI(TAG, "%s", log_text);
    }

    int pub_ret = my_mqtt_pub(topic, json);
    if (pub_ret < 0) {
        ESP_LOGE(TAG, "Failed to publish MQTT payload, ret=%d topic=%s", pub_ret, topic);
        return -2;
    }
    return 0;
}

/* Connection lifecycle (start/stop/reconnect) is owned by app_process.c via mqtt_ctrl_start();
 * this just waits for the transport to report connected. */
static int Agent_EnsureMqttConnected(uint32_t timeout_ms)
{
    uint32_t waited_ms = 0;

    if (mqtt_ctrl_connected()) {
        return 0;
    }

    while (waited_ms < timeout_ms) {
        if (mqtt_ctrl_connected()) {
            return 0;
        }
        vTaskDelay(pdMS_TO_TICKS(AGENT_MQTT_RESPONSE_WAIT_STEP_MS));
        waited_ms += AGENT_MQTT_RESPONSE_WAIT_STEP_MS;
    }

    return mqtt_ctrl_connected() ? 0 : -1;
}

static int Agent_Publish_Command_Envelope(const char *envelope)
{
    for (int attempt = 1; attempt <= AGENT_MQTT_RESPONSE_PUBLISH_ATTEMPTS; ++attempt) {
        if (Agent_EnsureMqttConnected(AGENT_MQTT_RESPONSE_CONNECT_WAIT_MS) != 0) {
            ESP_LOGE(TAG, "Agent_Publish_Command_Envelope: MQTT not connected before attempt %d", attempt);
            continue;
        }

        int pub_ret = my_mqtt_pub(g_agent_iot_ctx.pub_req, envelope);
        if (pub_ret >= 0) {
            return 0;
        }

        ESP_LOGE(TAG, "Agent_Publish_Command_Envelope: publish attempt %d failed %d", attempt, pub_ret);
    }

    return -5;
}

/* --- Response sending helpers (build inner response, wrap in content-instance envelope and publish) --- */
static int Agent_Send_Command_ContentInstance(const char *commandId, const char *name, const char *commandType, const char *recordId, const char *responseDataJson)
{
    if (!commandId || !name) return -1;

    CommandResponseMeta meta = { commandId, name, commandType ? commandType : "", recordId ? recordId : "" };
    /* JSON_BUFFER_SIZE (2048) buffers: heap-allocated rather than two stack
     * arrays, since this is called deep inside the MQTT message handling
     * chain (process_task) where stack headroom is tight. */
    char *cmdDoc = (char *)calloc(1, JSON_BUFFER_SIZE);
    if (!cmdDoc) {
        ESP_LOGE(TAG, "Agent_Send_Command_ContentInstance: OOM allocating cmdDoc");
        return -5;
    }
    int ret = PlatformMessenger_Build_Command_Envelope(&meta, responseDataJson ? responseDataJson : "", cmdDoc, JSON_BUFFER_SIZE);
    if (ret < 0) {
        ESP_LOGE(TAG, "Agent_Send_Command_ContentInstance: Build_Command_Envelope failed %d", ret);
        free(cmdDoc);
        return -2;
    }

    char *envelope = (char *)calloc(1, JSON_BUFFER_SIZE);
    if (!envelope) {
        ESP_LOGE(TAG, "Agent_Send_Command_ContentInstance: OOM allocating envelope");
        free(cmdDoc);
        return -5;
    }
    ret = PlatformMessenger_Send_Content_Instance_Command(cmdDoc, envelope, JSON_BUFFER_SIZE);
    free(cmdDoc);
    if (ret < 0) {
        ESP_LOGE(TAG, "Agent_Send_Command_ContentInstance: Send_Content_Instance_Command failed %d", ret);
        free(envelope);
        return -3;
    }

    /* publish using prepared pub_req topic */
    if (g_agent_iot_ctx.pub_req[0] == '\0') {
        ESP_LOGE(TAG, "Agent_Send_Command_ContentInstance: pub_req not configured");
        free(envelope);
        return -4;
    }

    int pub_ret = Agent_Publish_Command_Envelope(envelope);
    if (pub_ret != 0) {
        free(envelope);
        return pub_ret;
    }

    // ESP_LOGI(TAG, "Published command response: %s", envelope);
    free(envelope);
    return 0;
}

static int Agent_Send_PlaySpeaker_Response(const char *dataJson)
{
    char *resp = (char *)calloc(1, JSON_BUFFER_SIZE);
    if (!resp) {
        ESP_LOGE(TAG, "Agent_Send_PlaySpeaker_Response: OOM allocating resp");
        return -1;
    }
    int ret = PlatformMessenger_Build_ResponseData_PlaySpeaker(true, "0", dataJson ? dataJson : "", resp, JSON_BUFFER_SIZE);
    if (ret < 0) {
        free(resp);
        return -1;
    }
    int send_ret = Agent_Send_Command_ContentInstance(g_last_cmd.commandId[0] ? g_last_cmd.commandId : "", g_last_cmd.name[0] ? g_last_cmd.name : "", g_last_cmd.commandType[0] ? g_last_cmd.commandType : "", g_last_cmd.recordId[0] ? g_last_cmd.recordId : "", resp);
    free(resp);
    return send_ret;
}

static int Agent_Send_Commission_ResponseWithCmd(const Agent_LastCmd_t *cmd, unsigned long timestamp)
{
    const Agent_LastCmd_t *meta = (cmd != NULL) ? cmd : &g_last_cmd;
    char *resp = (char *)calloc(1, JSON_BUFFER_SIZE);
    if (!resp) {
        ESP_LOGE(TAG, "Agent_Send_Commission_ResponseWithCmd: OOM allocating resp");
        return -1;
    }
    int ret = PlatformMessenger_Build_ResponseData_Commission(true, "0", timestamp ? timestamp : (unsigned long)time(NULL), resp, JSON_BUFFER_SIZE);
    if (ret < 0) {
        free(resp);
        return -1;
    }
    int send_ret = Agent_Send_Command_ContentInstance(meta->commandId[0] ? meta->commandId : "",
                                              meta->name[0] ? meta->name : "",
                                              meta->commandType[0] ? meta->commandType : "",
                                              meta->recordId[0] ? meta->recordId : "",
                                              resp);
    free(resp);
    return send_ret;
}

static int Agent_Send_Commission_Response(unsigned long timestamp)
{
    return Agent_Send_Commission_ResponseWithCmd(NULL, timestamp);
}

/* Shared factory cleanup: multibank voice directories + transaction history.
 * Used by both the MQTT commission remove flow (prv_commission_reset_worker)
 * and the local button-triggered factory reset. Callers must publish their
 * remove/ack message BEFORE this and follow with reset_factory() + reboot. */
int Agent_Factory_Cleanup_Files(void)
{
    int result = 0;

    /* Drop the downloaded bank voice package (multibank dirs) so the device
     * boots back on the default regional voices. Retries briefly in case an
     * unzip is holding the claim. */
    esp_err_t del_ret = Audio_DeleteVoiceMultibankFiles();
    for (int retry = 0; del_ret == ESP_ERR_INVALID_STATE && retry < 3; ++retry) {
        vTaskDelay(pdMS_TO_TICKS(500));
        del_ret = Audio_DeleteVoiceMultibankFiles();
    }
    if (del_ret != ESP_OK) {
        ESP_LOGW(TAG, "factory cleanup: multibank voice cleanup failed (%s)",
                 esp_err_to_name(del_ret));
        result = -1;
    } else {
        ESP_LOGI(TAG, "factory cleanup: multibank voice directories deleted");
    }

    /* Clear the persisted transaction history (file + RAM buffer). */
    if (remove(PATH_TRANSACTION_FILE) != 0 && errno != ENOENT) {
        ESP_LOGW(TAG, "factory cleanup: cannot delete %s (errno=%d)",
                 PATH_TRANSACTION_FILE, errno);
        result = -2;
    } else {
        ESP_LOGI(TAG, "factory cleanup: transaction history cleared");
    }
    reset_transaction_buffer();

    /* Legacy history file from older firmware; ignore if absent. */
    if (remove(TRANSACTION_LOG_PATH) != 0 && errno != ENOENT) {
        ESP_LOGW(TAG, "factory cleanup: cannot delete legacy %s (errno=%d)",
                 TRANSACTION_LOG_PATH, errno);
    }

    return result;
}

static void prv_commission_reset_worker(void *param)
{
    Agent_LastCmd_t last_cmd = {0};
    (void)param;

    memcpy(&last_cmd, &g_commission_reset_cmd, sizeof(last_cmd));

    ESP_LOGI(TAG, "commission reset worker: started");

    /* Let the current MQTT callback publish ACK before reusing the client. */
    vTaskDelay(pdMS_TO_TICKS(300));

    if (Agent_Send_Commission_ResponseWithCmd(&last_cmd, (unsigned long)time(NULL)) != 0) {
        ESP_LOGW(TAG, "commission reset worker: failed to publish commission response");
    } else {
        ESP_LOGI(TAG, "commission reset worker: commission response published");
    }

    /* Give the response a short head start before sending reset-side MQTT traffic. */
    vTaskDelay(pdMS_TO_TICKS(500));

    Agent_Factory_Cleanup_Files();

    /* Wipe persisted identity so the device re-provisions (new HTTP token request) after reboot. */
    esp_err_t reset_ret = reset_factory();
    ESP_LOGI(TAG, "commission reset worker: data_login reset (%s), rebooting soon",
             esp_err_to_name(reset_ret));

    /* No50 = "Huy ket noi thanh cong, dang thuc hien khoi dong lai thiet bi",
     * No51 = ban that bai. Truoc day cho o day 6s ma khong phat gi ca nen nguoi
     * dung khong bao gio nghe cau ket. Cat moi tieng dang cho (giong luong
     * factory-reset bang phim trong app_process.c) roi phat DONG BO: PlayMP3File
     * chi tra ve khi cau da phat het, nen esp_restart() ben duoi khong the cat
     * ngang. Cau nay dai ~4s - da du thay cho 6s cho mu cu de MQTT kip day not
     * ban tin phan hoi da publish o tren. */
    audio_player_stop();
    PlayMP3File(reset_ret == ESP_OK ? NO50 : NO51);

    vTaskDelay(pdMS_TO_TICKS(500));
    ESP_LOGI(TAG, "commission reset worker: calling esp_restart()");
    esp_restart();

    g_commission_reset_in_progress = 0;
    vTaskDelete(NULL);
}

static int Agent_ScheduleCommissionReset(void)
{
    if (g_commission_reset_in_progress) {
        return 1;
    }

    memcpy(&g_commission_reset_cmd, &g_last_cmd, sizeof(g_commission_reset_cmd));
    g_commission_reset_in_progress = 1;

    if (xTaskCreate(prv_commission_reset_worker, "commission_reset", AGENT_COMMISSION_RESET_STACK_SIZE,
                     NULL, 5, NULL) != pdPASS) {
        g_commission_reset_in_progress = 0;
        ESP_LOGE(TAG, "commission reset worker: thread create failed");
        return -1;
    }

    return 0;
}

static bool prv_brand_wait_for_download(const Agent_BrandUpdateCtx_t *ctx,
                                        const char **fail_reason, struct stat *out_st)
{
    long long last_size = -1;
    int stable_count = 0;
    TickType_t started = xTaskGetTickCount();
    while ((uint32_t)((xTaskGetTickCount() - started) * portTICK_PERIOD_MS)
               < AGENT_BRAND_DOWNLOAD_TIMEOUT_MS) {
        vTaskDelay(pdMS_TO_TICKS(AGENT_BRAND_DOWNLOAD_POLL_MS));

        agent_download_state_t dl_state = g_brand_dl_state;

        if (dl_state == AGENT_DL_DONE_FAIL) {
            *fail_reason = "download failed";
            return false;
        }

        if (stat(ctx->zipPath, out_st) != 0 || out_st->st_size <= 0) {

            continue;
        }

        if (dl_state == AGENT_DL_DONE_OK) {
            return true;
        }

        if (ctx->expectedSize > 0 && (long long)out_st->st_size >= ctx->expectedSize) {
            return true;
        }

        if ((long long)out_st->st_size == last_size) {
            if (++stable_count >= AGENT_BRAND_DOWNLOAD_STABLE_POLLS) {
                return true;
            }
        } else {
            stable_count = 0;
            last_size = out_st->st_size;
        }
    }
    *fail_reason = "download timeout";
    return false;
}

static void prv_brand_update_worker(void *param)
{
    led_task_post(LED_EVT_BANK_CFG_BEGIN);
    mqtt_ctrl_cancel_delayed_start();
    my_mqtt_end();
    esp_err_t ps_err = esp_wifi_set_ps(WIFI_PS_NONE);
    if (ps_err != ESP_OK) {
        ESP_LOGW(TAG, "brand update worker: failed to disable wifi power save: %s",
                 esp_err_to_name(ps_err));
    }

    PlayMP3File(NO53);
    Agent_BrandUpdateCtx_t ctx;
    struct stat st = {0};
    bool ok;
    const char *fail_reason = "download timeout";
    (void)param;

    memcpy(&ctx, &g_brand_update_ctx, sizeof(ctx));

    ESP_LOGI(TAG, "brand update worker: waiting for download of %s", ctx.zipPath);

    ok = prv_brand_wait_for_download(&ctx, &fail_reason, &st);

    if (!ok && !wifi_tcp_is_connected() && ctx.url[0]) {
        ESP_LOGW(TAG, "brand update worker: %s (network down), waiting up to %ds for it to return",
                 fail_reason, AGENT_BANK_NET_RETRY_TIMEOUT_MS / 1000);
        TickType_t wait_started = xTaskGetTickCount();
        bool net_back = false;
        while ((uint32_t)((xTaskGetTickCount() - wait_started) * portTICK_PERIOD_MS)
                   < AGENT_BANK_NET_RETRY_TIMEOUT_MS) {
            vTaskDelay(pdMS_TO_TICKS(AGENT_BANK_NET_RETRY_POLL_MS));
            if (wifi_tcp_is_connected()) {
                net_back = true;
                break;
            }
        }

        if (net_back) {
            ESP_LOGI(TAG, "brand update worker: network back, retrying download of %s", ctx.url);
            remove(ctx.zipPath);
            g_brand_dl_state = AGENT_DL_PENDING;
            int dl_ret = Https_Download_WithResult(ctx.url, ctx.zipPath, HTTP_DOWNLOAD_TYPE_FILE,
                                                    prv_brand_download_done_cb, NULL);
            if (dl_ret == 0) {
                fail_reason = "download timeout";
                ok = prv_brand_wait_for_download(&ctx, &fail_reason, &st);
            } else {
                ESP_LOGE(TAG, "brand update worker: retry failed to start download, ret=%d", dl_ret);
                fail_reason = "retry failed to start";
            }
        } else {
            ESP_LOGE(TAG, "brand update worker: network still down after %ds, giving up",
                     AGENT_BANK_NET_RETRY_TIMEOUT_MS / 1000);
            fail_reason = "network unreachable";
        }
    }

    if (!ok) {
        ESP_LOGE(TAG, "brand update worker: %s for %s", fail_reason, ctx.zipPath);
        remove(ctx.zipPath);
        if (Agent_SavePendingBrandUpdateResponse(&ctx.cmd, false) != 0) {
            ESP_LOGE(TAG, "brand update worker: failed to persist pending failure response");
        }

        led_task_post(LED_EVT_BANK_CFG_END);
        PlayMP3File(NO55);
        vTaskDelay(pdMS_TO_TICKS(1000));
        ESP_LOGI(TAG, "brand update worker: calling esp_restart() after failed config");
        esp_restart();

        g_brand_update_in_progress = 0;
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "brand update worker: download complete (%lld bytes) -> %s",
             (long long)st.st_size, ctx.zipPath);

    BrandVoiceConfig new_cfg = { ctx.brandName, ctx.voiceVersion };
    if (Save_Config(&new_cfg) != 0) {
        ESP_LOGE(TAG, "brand update worker: Save_Config failed");
    } else {
        ESP_LOGI(TAG, "brand update worker: brandName=%s voiceVersion=%s saved",
                 ctx.brandName, ctx.voiceVersion);
    }

    PlayMP3File("No54.mp3");
    if (Agent_SavePendingBrandUpdateResponse(&ctx.cmd, true) != 0) {
        ESP_LOGE(TAG, "brand update worker: failed to persist pending success response");
    }

    ESP_LOGI(TAG, "brand update worker: calling esp_restart()");
    esp_restart();

    g_brand_update_in_progress = 0;
    vTaskDelete(NULL);
}

static int Agent_ScheduleBrandUpdate(const BrandVoiceConfig *cfg, const char *url,
                                     const char *zipPath, long long expectedSize)
{
    if (!cfg || !cfg->brandName || !cfg->brandName[0] || !zipPath || !zipPath[0]) {
        return -2;
    }

    memset(&g_brand_update_ctx, 0, sizeof(g_brand_update_ctx));
    strncpy(g_brand_update_ctx.brandName, cfg->brandName, sizeof(g_brand_update_ctx.brandName) - 1);
    if (cfg->voiceVersion) {
        strncpy(g_brand_update_ctx.voiceVersion, cfg->voiceVersion, sizeof(g_brand_update_ctx.voiceVersion) - 1);
    }
    strncpy(g_brand_update_ctx.zipPath, zipPath, sizeof(g_brand_update_ctx.zipPath) - 1);
    if (url) {
        strncpy(g_brand_update_ctx.url, url, sizeof(g_brand_update_ctx.url) - 1);
    }
    g_brand_update_ctx.expectedSize = expectedSize;
    memcpy(&g_brand_update_ctx.cmd, &g_last_cmd, sizeof(g_brand_update_ctx.cmd));

    g_brand_update_in_progress = 1;

    if (xTaskCreate(prv_brand_update_worker, "brand_update", AGENT_BRAND_UPDATE_STACK_SIZE,
                     NULL, 5, NULL) != pdPASS) {
        g_brand_update_in_progress = 0;
        ESP_LOGE(TAG, "configBrandName: failed to create brand update worker task");
        return -1;
    }

    return 0;
}

/* --- updateVoice: cap nhat goi voice general, chay ngam --- */

static int Agent_Send_VoiceUpdate_Response(const Agent_LastCmd_t *cmd, bool success, const char *error)
{
    const Agent_LastCmd_t *meta = (cmd != NULL) ? cmd : &g_last_cmd;
    char data[160];

    if (success) {
        snprintf(data, sizeof(data), "{\"status\":\"success\"}");
    } else {
        snprintf(data, sizeof(data), "{\"status\":\"failed\",\"error\":\"%s\"}",
                 (error && error[0]) ? error : "unknown");
    }

    return Agent_Send_Command_ContentInstance(meta->commandId, meta->name,
                                              meta->commandType, meta->recordId, data);
}

static void prv_voice_update_worker(void *param)
{
    Agent_VoiceUpdateCtx_t ctx;
    struct stat st;
    uint32_t waited_ms = 0;
    bool downloaded = false;
    int apply_ret;
    (void)param;

    memcpy(&ctx, &g_voice_update_ctx, sizeof(ctx));

    ESP_LOGI(TAG, "updateVoice worker: waiting for %s (expect %lld bytes)",
             PATH_VOICE_UPDATE_ZIP, ctx.expectedSize);

    while (waited_ms < AGENT_VOICE_DOWNLOAD_TIMEOUT_MS) {
        vTaskDelay(pdMS_TO_TICKS(AGENT_VOICE_DOWNLOAD_POLL_MS));
        waited_ms += AGENT_VOICE_DOWNLOAD_POLL_MS;

        if (stat(PATH_VOICE_UPDATE_ZIP, &st) != 0 || st.st_size <= 0) {
            continue;
        }
        if (ctx.expectedSize > 0 && (long long)st.st_size < ctx.expectedSize) {
            continue;
        }
        downloaded = true;
        break;
    }

    if (!downloaded) {
        ESP_LOGE(TAG, "updateVoice worker: download timed out for %s", PATH_VOICE_UPDATE_ZIP);
        remove(PATH_VOICE_UPDATE_ZIP);
        Agent_Send_VoiceUpdate_Response(&ctx.cmd, false, "download timeout");
        g_voice_update_in_progress = 0;
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "updateVoice worker: download complete (%lld bytes)", (long long)st.st_size);
    waited_ms = 0;
    while (Audio_IsUnzipBusy() && waited_ms < AGENT_VOICE_UNZIP_WAIT_MS) {
        vTaskDelay(pdMS_TO_TICKS(AGENT_VOICE_DOWNLOAD_POLL_MS));
        waited_ms += AGENT_VOICE_DOWNLOAD_POLL_MS;
    }
    apply_ret = VoiceUpdate_Startup();

    if (apply_ret == VOICE_UPDATE_OK) {
        if (ctx.voiceVersion[0] != '\0') {
            Audio_WriteVersion(AUDIO_VERSION_FILE, ctx.voiceVersion);
        }
        ESP_LOGI(TAG, "updateVoice worker: applied, voiceGeneralVersion=%s",
                 Audio_ReadVersion(AUDIO_VERSION_FILE));
        Agent_Send_VoiceUpdate_Response(&ctx.cmd, true, NULL);
    } else {
        char err[40];
        snprintf(err, sizeof(err), "apply failed (%d)", apply_ret);
        ESP_LOGE(TAG, "updateVoice worker: %s", err);
        Agent_Send_VoiceUpdate_Response(&ctx.cmd, false, err);
    }
    g_voice_update_in_progress = 0;
    vTaskDelete(NULL);
}

static int Agent_ScheduleVoiceUpdate(const char *voiceVersion, long long expectedSize)
{
    memset(&g_voice_update_ctx, 0, sizeof(g_voice_update_ctx));
    if (voiceVersion) {
        strncpy(g_voice_update_ctx.voiceVersion, voiceVersion,
                sizeof(g_voice_update_ctx.voiceVersion) - 1);
    }
    g_voice_update_ctx.expectedSize = expectedSize;
    memcpy(&g_voice_update_ctx.cmd, &g_last_cmd, sizeof(g_voice_update_ctx.cmd));

    if (xTaskCreate(prv_voice_update_worker, "voice_upd", AGENT_VOICE_UPDATE_STACK_SIZE,
                     NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "updateVoice: failed to create voice update worker task");
        return -1;
    }

    return 0;
}
static int Agent_SavePendingOtaResponse(const Agent_LastCmd_t *cmd, bool success, const char *error)
{
    if (!cmd) return -1;

    cJSON *root = cJSON_CreateObject();
    if (!root) return -2;

    cJSON_AddStringToObject(root, "commandId", cmd->commandId);
    cJSON_AddStringToObject(root, "name", cmd->name);
    cJSON_AddStringToObject(root, "commandType", cmd->commandType);
    cJSON_AddStringToObject(root, "recordId", cmd->recordId);
    cJSON_AddStringToObject(root, "otaStatus", success ? "success" : "failed");
    cJSON_AddStringToObject(root, "error", error ? error : "");

    char *txt = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!txt) return -2;

    FILE *f = fopen(AGENT_FW_OTA_PENDING_FILE, "w");
    if (!f) {
        ESP_LOGE(TAG, "SavePendingOtaResponse: cannot open %s", AGENT_FW_OTA_PENDING_FILE);
        free(txt);
        return -3;
    }
    size_t len = strlen(txt);
    size_t written = fwrite(txt, 1, len, f);
    fclose(f);
    free(txt);

    if (written != len) {
        ESP_LOGE(TAG, "SavePendingOtaResponse: short write (%u/%u)", (unsigned)written, (unsigned)len);
        remove(AGENT_FW_OTA_PENDING_FILE);
        return -4;
    }

    ESP_LOGI(TAG, "SavePendingOtaResponse: saved otaStatus=%s for commandId=%s",
             success ? "success" : "failed", cmd->commandId);
    return 0;
}

static int Agent_LoadPendingOtaResponse(Agent_LastCmd_t *cmd, bool *success, char *error, size_t error_size)
{
    if (!cmd || !success) return -1;

    FILE *f = fopen(AGENT_FW_OTA_PENDING_FILE, "r");
    if (!f) return -2;

    char buf[512] = {0};
    size_t len = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    if (len == 0) return -3;

    cJSON *root = cJSON_Parse(buf);
    if (!root) return -3;

    memset(cmd, 0, sizeof(*cmd));
    Agent_CopyJsonString(root, "commandId", cmd->commandId, sizeof(cmd->commandId));
    Agent_CopyJsonString(root, "name", cmd->name, sizeof(cmd->name));
    Agent_CopyJsonString(root, "commandType", cmd->commandType, sizeof(cmd->commandType));
    Agent_CopyJsonString(root, "recordId", cmd->recordId, sizeof(cmd->recordId));

    const char *status = Agent_JsonString(cJSON_GetObjectItem(root, "otaStatus"));
    *success = (status && strcmp(status, "success") == 0);

    if (error && error_size > 0) {
        error[0] = '\0';
        const char *err_str = Agent_JsonString(cJSON_GetObjectItem(root, "error"));
        if (err_str) {
            strncpy(error, err_str, error_size - 1);
            error[error_size - 1] = '\0';
        }
    }

    cJSON_Delete(root);
    return 0;
}

/* Build otaStatus responseData and publish it wrapped in the shared command
 * envelope (same path as playSpeaker/commission responses). */
static int Agent_Send_UpdateFirmware_Ota_Response(const Agent_LastCmd_t *cmd, bool success, const char *errorCode)
{
    const Agent_LastCmd_t *meta = (cmd != NULL) ? cmd : &g_last_cmd;

    char *resp = (char *)calloc(1, JSON_BUFFER_SIZE);
    if (!resp) {
        ESP_LOGE(TAG, "Agent_Send_UpdateFirmware_Ota_Response: OOM allocating resp");
        return -1;
    }
    int ret = PlatformMessenger_Build_ResponseData_UpdateFirmwareOta(success, errorCode,
                                                                     (unsigned long)time(NULL),
                                                                     resp, JSON_BUFFER_SIZE);
    if (ret < 0) {
        free(resp);
        return -1;
    }
    int send_ret = Agent_Send_Command_ContentInstance(meta->commandId[0] ? meta->commandId : "",
                                                      meta->name[0] ? meta->name : "",
                                                      meta->commandType[0] ? meta->commandType : "",
                                                      meta->recordId[0] ? meta->recordId : "",
                                                      resp);
    free(resp);
    return send_ret;
}

/* OTA task result hook: persist the outcome so the response survives the
 * reboot that follows in both success and failure cases. */
static void prv_fw_ota_result_cb(bool success, esp_err_t err)
{
    if (g_fw_ota_cmd.commandId[0] == '\0' && g_fw_ota_cmd.name[0] == '\0') {
        ESP_LOGW(TAG, "OTA result without command context, no response will be queued");
        return;
    }

    const char *reason = success ? NULL : esp_err_to_name(err);
    if (Agent_SavePendingOtaResponse(&g_fw_ota_cmd, success, reason) != 0) {
        ESP_LOGE(TAG, "failed to persist pending OTA response");
    }
    memset(&g_fw_ota_cmd, 0, sizeof(g_fw_ota_cmd));
}

/* Called after every post-registration MQTT message: if a pending OTA
 * response marker exists, publish it and delete the marker on success.
 * Publish failures keep the file, so it retries (throttled) forever. */
static void Agent_TrySendPendingOtaResponse(void)
{
    static TickType_t s_next_try_tick = 0;
    struct stat st;

    if (stat(AGENT_FW_OTA_PENDING_FILE, &st) != 0) {
        return;
    }

    TickType_t now = xTaskGetTickCount();
    if (s_next_try_tick != 0 && (int32_t)(now - s_next_try_tick) < 0) {
        return;
    }
    s_next_try_tick = now + pdMS_TO_TICKS(AGENT_FW_OTA_RESPONSE_RETRY_MS);

    Agent_LastCmd_t cmd;
    bool success = false;
    char error[96] = {0};
    if (Agent_LoadPendingOtaResponse(&cmd, &success, error, sizeof(error)) != 0) {
        ESP_LOGE(TAG, "pending OTA response marker unreadable, dropping %s", AGENT_FW_OTA_PENDING_FILE);
        remove(AGENT_FW_OTA_PENDING_FILE);
        return;
    }

    ESP_LOGI(TAG, "sending pending OTA response: otaStatus=%s commandId=%s",
             success ? "success" : "failed", cmd.commandId);

    if (Agent_Send_UpdateFirmware_Ota_Response(&cmd, success, error[0] ? error : NULL) == 0) {
        remove(AGENT_FW_OTA_PENDING_FILE);
        ESP_LOGI(TAG, "pending OTA response published, marker removed");
    } else {
        ESP_LOGW(TAG, "pending OTA response publish failed, will retry");
    }
}

/* --- configBrandName response (persisted across the post-brand-update reboot,
 * cung co che voi pending OTA response o tren) --- */

static int Agent_SavePendingBrandUpdateResponse(const Agent_LastCmd_t *cmd, bool success)
{
    if (!cmd) return -1;

    cJSON *root = cJSON_CreateObject();
    if (!root) return -2;

    cJSON_AddStringToObject(root, "commandId", cmd->commandId);
    cJSON_AddStringToObject(root, "name", cmd->name);
    cJSON_AddStringToObject(root, "commandType", cmd->commandType);
    cJSON_AddStringToObject(root, "recordId", cmd->recordId);
    cJSON_AddStringToObject(root, "brandStatus", success ? "success" : "failed");

    char *txt = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!txt) return -2;

    FILE *f = fopen(AGENT_BRAND_UPDATE_PENDING_FILE, "w");
    if (!f) {
        ESP_LOGE(TAG, "SavePendingBrandUpdateResponse: cannot open %s", AGENT_BRAND_UPDATE_PENDING_FILE);
        free(txt);
        return -3;
    }
    size_t len = strlen(txt);
    size_t written = fwrite(txt, 1, len, f);
    fclose(f);
    free(txt);

    if (written != len) {
        ESP_LOGE(TAG, "SavePendingBrandUpdateResponse: short write (%u/%u)", (unsigned)written, (unsigned)len);
        remove(AGENT_BRAND_UPDATE_PENDING_FILE);
        return -4;
    }

    ESP_LOGI(TAG, "SavePendingBrandUpdateResponse: saved brandStatus=%s for commandId=%s",
             success ? "success" : "failed", cmd->commandId);
    return 0;
}

static int Agent_LoadPendingBrandUpdateResponse(Agent_LastCmd_t *cmd, bool *success)
{
    if (!cmd || !success) return -1;

    FILE *f = fopen(AGENT_BRAND_UPDATE_PENDING_FILE, "r");
    if (!f) return -2;

    char buf[512] = {0};
    size_t len = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    if (len == 0) return -3;

    cJSON *root = cJSON_Parse(buf);
    if (!root) return -3;

    memset(cmd, 0, sizeof(*cmd));
    Agent_CopyJsonString(root, "commandId", cmd->commandId, sizeof(cmd->commandId));
    Agent_CopyJsonString(root, "name", cmd->name, sizeof(cmd->name));
    Agent_CopyJsonString(root, "commandType", cmd->commandType, sizeof(cmd->commandType));
    Agent_CopyJsonString(root, "recordId", cmd->recordId, sizeof(cmd->recordId));

    const char *status = Agent_JsonString(cJSON_GetObjectItem(root, "brandStatus"));
    *success = (status && strcmp(status, "success") == 0);

    cJSON_Delete(root);
    return 0;
}

/* Called after every post-registration MQTT message: if a pending
 * configBrandName response marker exists, publish it and delete the marker
 * on success. Publish failures keep the file, so it retries (throttled)
 * forever - same pattern as Agent_TrySendPendingOtaResponse(). */
static void Agent_TrySendPendingBrandUpdateResponse(void)
{
    static TickType_t s_next_try_tick = 0;
    struct stat st;

    if (stat(AGENT_BRAND_UPDATE_PENDING_FILE, &st) != 0) {
        return;
    }

    TickType_t now = xTaskGetTickCount();
    if (s_next_try_tick != 0 && (int32_t)(now - s_next_try_tick) < 0) {
        return;
    }
    s_next_try_tick = now + pdMS_TO_TICKS(AGENT_BRAND_UPDATE_RESPONSE_RETRY_MS);

    Agent_LastCmd_t cmd;
    bool success = false;
    if (Agent_LoadPendingBrandUpdateResponse(&cmd, &success) != 0) {
        ESP_LOGE(TAG, "pending brand update response marker unreadable, dropping %s",
                 AGENT_BRAND_UPDATE_PENDING_FILE);
        remove(AGENT_BRAND_UPDATE_PENDING_FILE);
        return;
    }

    ESP_LOGI(TAG, "sending pending configBrandName response: brandStatus=%s commandId=%s",
             success ? "success" : "failed", cmd.commandId);

    int send_ret = Agent_Send_Command_ContentInstance(
        cmd.commandId[0] ? cmd.commandId : "",
        cmd.name[0] ? cmd.name : "",
        cmd.commandType[0] ? cmd.commandType : "",
        cmd.recordId[0] ? cmd.recordId : "",
        success ? "{\"status\":\"success\"}" : "{\"status\":\"failed\"}");

    if (send_ret == 0) {
        remove(AGENT_BRAND_UPDATE_PENDING_FILE);
        ESP_LOGI(TAG, "pending configBrandName response published, marker removed");
    } else {
        ESP_LOGW(TAG, "pending configBrandName response publish failed, will retry");
    }
}

/* Build telemetry content JSON (device status) used for bootstrap */
static int Agent_BuildBootstrapTelemetryContent(char *output, size_t output_size)
{
    DeviceStatusRuntimeFields runtime_fields;
    if (!output || output_size == 0) {
        return -1;
    }

    char *status_payload = (char *)malloc(JSON_BUFFER_SIZE);
    if (!status_payload) return -2;
    memset(status_payload, 0, JSON_BUFFER_SIZE);

    /* Assemble a runtime DeviceStatusPayload then call message builder */
    DeviceStatusPayload payload = {0};
    BrandVoiceConfig config = Get_Config();
    PlatformMessenger_Fill_Runtime_DeviceStatusPayload(&payload, &runtime_fields, &config);

    if (PlatformMessenger_Build_Data_DeviceStatus(&payload, true, true, status_payload, JSON_BUFFER_SIZE) != 0) {
        strncpy(status_payload, "{}", JSON_BUFFER_SIZE - 1);
    }

    cJSON *status_obj = cJSON_Parse(status_payload);
    if (!status_obj) {
        status_obj = cJSON_CreateObject();
        if (!status_obj) {
            free(status_payload);
            return -2;
        }
    }

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        cJSON_Delete(status_obj);
        free(status_payload);
        return -2;
    }

    cJSON_AddStringToObject(root, "typeMessage", "telemetry");
    cJSON_AddNumberToObject(root, "timestamp", (double)time(NULL));

    cJSON *data_message = cJSON_CreateObject();
    cJSON *properties = cJSON_CreateObject();
    if (!data_message || !properties) {
        cJSON_Delete(root);
        cJSON_Delete(status_obj);
        free(status_payload);
        return -2;
    }

    cJSON_AddItemToObject(root, "dataMessage", data_message);
    cJSON_AddStringToObject(data_message, "connectivityType",
                            PlatformMessenger_Get_Active_Connectivity_Type());
    cJSON_AddItemToObject(data_message, "properties", properties);
    cJSON_AddStringToObject(properties, "command", "deviceTelemetry");
    cJSON_AddStringToObject(properties, "status", Agent_SafeStr(payload.status));
    cJSON_AddItemToObject(properties, "data", status_obj);

    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) {
        free(status_payload);
        return -3;
    }

    size_t json_len = strlen(json);
    if (json_len >= output_size) {
        cJSON_free(json);
        free(status_payload);
        return -4;
    }

    memcpy(output, json, json_len + 1);
    cJSON_free(json);
    free(status_payload);
    return 0;
}

/* Build a telemetry content-instance envelope for bootstrap */
static int Agent_BuildBootstrapTelemetryCi(char *output, size_t output_size)
{
    char *telemetry_content = (char *)malloc(JSON_BUFFER_SIZE);
    if (!telemetry_content) return -2;
    memset(telemetry_content, 0, JSON_BUFFER_SIZE);
    int telemetry_ret = Agent_BuildBootstrapTelemetryContent(telemetry_content, JSON_BUFFER_SIZE);
    if (telemetry_ret != 0) {
        ESP_LOGE(TAG, "Failed to build bootstrap telemetry content: %d", telemetry_ret);
        free(telemetry_content);
        return telemetry_ret;
    }

    char rqi[MAX_STRING_LENGTH] = {0};
    if (PlatformMessenger_Generate_Request_ID("rqi_tel_boot", rqi, sizeof(rqi)) != 0) {
        free(telemetry_content);
        return -1;
    }

    int ret = PlatformMessenger_Send_Content_Instance_Telemetry(telemetry_content, rqi, output, output_size);
    free(telemetry_content);
    return ret;
}

static volatile bool s_battery_update_pending = false;
static volatile int s_pending_battery_percent = -1;

/* Build noi dung ban tin doi pin 5% - dung dung cau truc "updateData" ben
 * Vanstone (BatteryChangeSendToBE -> sendDeviceStatusUpdate), gon nhe hon
 * han bao trang thai day du (deviceTelemetry) nen KHONG duoc dung chung
 * builder voi Agent_BuildBootstrapTelemetryCi. */
static int Agent_BuildBatteryUpdateCi(char *output, size_t output_size)
{
    char *battery_content = (char *)malloc(JSON_BUFFER_SIZE);
    if (!battery_content) return -2;
    memset(battery_content, 0, JSON_BUFFER_SIZE);

    int build_ret = PlatformMessenger_Build_Data_BatteryUpdate(s_pending_battery_percent,
                                                                battery_content, JSON_BUFFER_SIZE);
    if (build_ret != 0) {
        ESP_LOGE(TAG, "Failed to build battery-update content: %d", build_ret);
        free(battery_content);
        return build_ret;
    }

    char rqi[MAX_STRING_LENGTH] = {0};
    if (PlatformMessenger_Generate_Request_ID("rqi_tel_batt", rqi, sizeof(rqi)) != 0) {
        free(battery_content);
        return -1;
    }

    int ret = PlatformMessenger_Send_Content_Instance_Telemetry(battery_content, rqi, output, output_size);
    free(battery_content);
    return ret;
}

void Agent_NotifyBatteryChanged(int percent)
{
    s_pending_battery_percent = percent;

    if (!g_agent_iot_ctx.telemetry_cnt_done || !mqtt_ctrl_connected()) {
        /* Container not created yet or MQTT down right now - flushed later by
         * Agent_TrySendPendingBatteryUpdate() (same retry point as the
         * pending OTA response). */
        s_battery_update_pending = true;
        return;
    }

    int ret = Agent_BuildAndEnqueueWithTrace(Agent_BuildBatteryUpdateCi,
                                             g_agent_iot_ctx.pub_req,
                                             "Enqueue battery-change telemetry update");
    if (ret < 0) {
        ESP_LOGW(TAG, "battery-change telemetry publish failed (percent=%d), will retry", percent);
        s_battery_update_pending = true;
    } else {
        s_battery_update_pending = false;
    }
}

/* Called after every post-registration MQTT message (same hook as
 * Agent_TrySendPendingOtaResponse) to flush a battery update that couldn't be
 * sent immediately (container not ready yet / MQTT was down). */
static void Agent_TrySendPendingBatteryUpdate(void)
{
    if (!s_battery_update_pending) {
        return;
    }
    if (!g_agent_iot_ctx.telemetry_cnt_done || !mqtt_ctrl_connected()) {
        return;
    }

    int ret = Agent_BuildAndEnqueueWithTrace(Agent_BuildBatteryUpdateCi,
                                             g_agent_iot_ctx.pub_req,
                                             "Enqueue pending battery-change telemetry update");
    if (ret >= 0) {
        s_battery_update_pending = false;
    }
}

/* Build a command content-instance envelope for bootstrap */
static int Agent_BuildBootstrapCommandCi(char *output, size_t output_size)
{
    char *command_content = (char *)malloc(JSON_BUFFER_SIZE);
    if (!command_content) return -2;
    memset(command_content, 0, JSON_BUFFER_SIZE);
    int cmd_ret = PlatformMessenger_Build_Data_Request_Transaction_History(5,
                                                                          "boot_record",
                                                                          command_content,
                                                                          JSON_BUFFER_SIZE);
    if (cmd_ret != 0) {
        ESP_LOGE(TAG, "Failed to build bootstrap command content: %d", cmd_ret);
        free(command_content);
        return cmd_ret;
    }

    char rqi[MAX_STRING_LENGTH] = {0};
    if (PlatformMessenger_Generate_Request_ID("rqi_cmd_boot", rqi, sizeof(rqi)) != 0) {
        free(command_content);
        return -1;
    }

    char *to_path = (char *)malloc(MAX_PATH_LENGTH);
    if (!to_path) { free(command_content); return -2; }
    memset(to_path, 0, MAX_PATH_LENGTH);
    snprintf(to_path, MAX_PATH_LENGTH, "%s%s/%s/%s",
             deviceConfig.cse_id_info,
             deviceConfig.cse_name_info,
             deviceConfig.device_Name,
             resourceNames.container.application);

    int ret = PlatformMessenger_Build_ContentInstance_Envelope(deviceConfig.aeid_info,
                                                            rqi,
                                                            to_path,
                                                            deviceConfig.device_Token,
                                                            command_content,
                                                            output,
                                                            output_size);
    free(command_content);
    free(to_path);
    return ret;
}

int Agent_IotPrepare(const connected_inf *inf, topic_mqtt *topic_out) {
    if(inf == NULL) {
        return -1;
    }

    memset(&g_agent_iot_ctx, 0, sizeof(g_agent_iot_ctx));

    PlatformMessenger_Init();
    PlatformMessenger_Set_Device_Config(inf->device_id, inf->device_name, inf->accessToken, "/in-cse", "/in-name");

    get_data_login();
    strncpy(g_data_login.deviceID, inf->device_id, sizeof(g_data_login.deviceID) - 1);
    g_data_login.deviceID[sizeof(g_data_login.deviceID) - 1] = '\0';
    strncpy(g_data_login.deviceName, inf->device_name, sizeof(g_data_login.deviceName) - 1);
    g_data_login.deviceName[sizeof(g_data_login.deviceName) - 1] = '\0';
    strncpy(g_data_login.token, inf->accessToken, sizeof(g_data_login.token) - 1);
    g_data_login.token[sizeof(g_data_login.token) - 1] = '\0';
    if (app_name[0] != '\0') {
        strncpy(g_data_login.appName, app_name, sizeof(g_data_login.appName) - 1);
        g_data_login.appName[sizeof(g_data_login.appName) - 1] = '\0';
    }
    update_data_login(&g_data_login);

    topic_mqtt topic = create_topic(*inf);
    g_topics = topic;
    strncpy(g_agent_iot_ctx.pub_req, topic.Pub_req, sizeof(g_agent_iot_ctx.pub_req) - 1);
    g_agent_iot_ctx.pub_req[sizeof(g_agent_iot_ctx.pub_req) - 1] = '\0';

    if(topic_out) {
        *topic_out = topic;
    }

    return 0;
}

/* Xoa sach tien do dang ky: khong giu lai buoc nao da thanh cong. */
void Agent_IotResetRegistration(void)
{
    g_agent_iot_ctx.ae_create_enqueued      = 0;
    g_agent_iot_ctx.oneM2m_post_ae_enqueued = 0;
    g_agent_iot_ctx.platform_cnt_done       = 0;
    g_agent_iot_ctx.platform_sub_done       = 0;
    g_agent_iot_ctx.app_cnt_done            = 0;
    g_agent_iot_ctx.app_sub_done            = 0;
    g_agent_iot_ctx.telemetry_cnt_done      = 0;
    g_agent_iot_ctx.connected_sent          = 0;
    g_agent_iot_ctx.connected_ack_processed = 0;
    g_agent_iot_ctx.telemetry_bootstrap_sent = 0;
    g_agent_iot_ctx.command_bootstrap_sent   = 0;
    g_agent_iot_ctx.platform_cnt_req_sent   = 0;
    g_agent_iot_ctx.platform_sub_req_sent   = 0;
    g_agent_iot_ctx.app_cnt_req_sent        = 0;
    g_agent_iot_ctx.app_sub_req_sent        = 0;
    g_agent_iot_ctx.telemetry_cnt_req_sent  = 0;
    g_reg_step_deadline_us = 0;
}

bool Agent_IotRegistrationDone(void)
{
    return g_agent_iot_ctx.oneM2m_post_ae_enqueued != 0;
}

int Agent_IotEnqueueCreateAe(void) {
    /* Luon chay lai tu dau, khong ke thua tien do phien truoc */
    Agent_IotResetRegistration();
    int ret = Agent_BuildAndEnqueueWithTrace(PlatformMessenger_Request_Create_AEID,
                                             g_agent_iot_ctx.pub_req,
                                             "Enqueue AE create request");
    if(ret >= 0) {
        g_agent_iot_ctx.ae_create_enqueued = 1;
        g_reg_step_deadline_us = esp_timer_get_time() + AGENT_REG_STEP_TIMEOUT_US;
    }
    return ret;
}

/* Goi dinh ky tu process_task. Mot buoc khong co response trong
 * AGENT_REG_STEP_TIMEOUT_US -> xoa sach tien do va chay lai chuoi tu AE create.
 * KHONG tuyen bo that bai o day: quyen do thuoc ve bo dem cua phien pair
 * (PAIRING_LINK_TIMEOUT_US trong app_process.c). */
void Agent_IotRegistrationTick(void)
{
    if (!g_agent_iot_ctx.ae_create_enqueued) return;
    if (g_agent_iot_ctx.oneM2m_post_ae_enqueued) return;
    if (g_reg_step_deadline_us == 0) return;
    if (esp_timer_get_time() < g_reg_step_deadline_us) return;

    ESP_LOGW(TAG, "Registration step timed out -> reset va chay lai tu AE create");
    Agent_IotEnqueueCreateAe();
}

void Agent_IotProcessRegistration(void) {
    // bk_led_apply_pattern(BK_PATTERN_BLINK_GREEN);
    if(!g_agent_iot_ctx.ae_create_enqueued) {
        return;
    }

    if(g_agent_iot_ctx.oneM2m_post_ae_enqueued) {
        Agent_TrySendPendingOtaResponse();
        Agent_TrySendPendingBrandUpdateResponse();
        Agent_TrySendPendingBatteryUpdate();
        return;
    }

    if(deviceConfig.aeid_info[0] == '\0') {
        return;
    }

    /* Co response day chuoi tien len -> gia han cho buoc sap gui */
    g_reg_step_deadline_us = esp_timer_get_time() + AGENT_REG_STEP_TIMEOUT_US;

    /* Follow legacy response-driven flow:
     * platform container -> platform subscription -> application container
     * -> application subscription -> telemetry container -> online message
     */

    if (!g_agent_iot_ctx.platform_cnt_done) {
        if (!g_agent_iot_ctx.platform_cnt_req_sent) {
            int ret = Agent_BuildAndEnqueueWithTrace(PlatformMessenger_Request_Create_Container_Platform,
                                                     g_agent_iot_ctx.pub_req,
                                                     "Enqueue platform container create request");
            if (ret >= 0) {
                g_agent_iot_ctx.platform_cnt_req_sent = 1;
            }
        }
        return;
    }

    if (!g_agent_iot_ctx.platform_sub_done) {
        if (!g_agent_iot_ctx.platform_sub_req_sent) {
            int ret = Agent_BuildAndEnqueueWithTrace(PlatformMessenger_Request_Create_Subscription_Platform,
                                                     g_agent_iot_ctx.pub_req,
                                                     "Enqueue platform subscription create request");
            if (ret >= 0) {
                g_agent_iot_ctx.platform_sub_req_sent = 1;
            }
        }
        return;
    }

    if (!g_agent_iot_ctx.app_cnt_done) {
        if (!g_agent_iot_ctx.app_cnt_req_sent) {
            int ret = Agent_BuildAndEnqueueWithTrace(PlatformMessenger_Request_Create_Container_Application,
                                                     g_agent_iot_ctx.pub_req,
                                                     "Enqueue application container create request");
            if (ret >= 0) {
                g_agent_iot_ctx.app_cnt_req_sent = 1;
            }
        }
        return;
    }

    if (!g_agent_iot_ctx.app_sub_done) {
        if (!g_agent_iot_ctx.app_sub_req_sent) {
            int ret = Agent_BuildAndEnqueueWithTrace(PlatformMessenger_Request_Create_Subscription_Application,
                                                     g_agent_iot_ctx.pub_req,
                                                     "Enqueue application subscription create request");
            if (ret >= 0) {
                g_agent_iot_ctx.app_sub_req_sent = 1;
            }
        }
        return;
    }

    if (!g_agent_iot_ctx.telemetry_cnt_done) {
        if (!g_agent_iot_ctx.telemetry_cnt_req_sent) {
            int ret = Agent_BuildAndEnqueueWithTrace(PlatformMessenger_Request_Create_Container_Telemetry,
                                                     g_agent_iot_ctx.pub_req,
                                                     "Enqueue telemetry container create request");
            if (ret >= 0) {
                g_agent_iot_ctx.telemetry_cnt_req_sent = 1;
            }
        }
        return;
    }

    if (!g_agent_iot_ctx.connected_sent) {
        if (deviceConfig.ri_platform[0] == '\0' && deviceConfig.ri_application[0] == '\0') {
            ESP_LOGI(TAG, "subscription RI not ready, send connected without sur");
        }

        int ret = Agent_BuildAndEnqueueWithTrace(PlatformMessenger_Send_Status_Connected,
                             g_agent_iot_ctx.pub_req,
                             "Enqueue device status content instance (connected)");
        if (ret >= 0) {
            g_agent_iot_ctx.connected_sent = 1;
            ESP_LOGI(TAG, "Connected status enqueued");
        }
        return;
    }

    if (!g_agent_iot_ctx.telemetry_bootstrap_sent) {
        int ret = Agent_BuildAndEnqueueWithTrace(Agent_BuildBootstrapTelemetryCi,
                                                 g_agent_iot_ctx.pub_req,
                                                 "Enqueue telemetry bootstrap content instance");
        if (ret >= 0) {
            g_agent_iot_ctx.telemetry_bootstrap_sent = 1;
        }
        return;
    }

    if (!g_agent_iot_ctx.command_bootstrap_sent) {
        int ret = Agent_BuildAndEnqueueWithTrace(Agent_BuildBootstrapCommandCi,
                                                 g_agent_iot_ctx.pub_req,
                                                 "Enqueue command bootstrap content instance");
        if (ret >= 0) {
            g_agent_iot_ctx.command_bootstrap_sent = 1;
        }
        return;
    }

    if (!g_agent_iot_ctx.oneM2m_post_ae_enqueued) {
        g_agent_iot_ctx.oneM2m_post_ae_enqueued = 1;
        g_reg_step_deadline_us = 0;   /* xong -> tat tick */
        ESP_LOGI(TAG, "Post-AE registration complete, telemetry and command bootstrap enqueued");
        /* First chance to deliver the OTA response pending from before reboot */
        Agent_TrySendPendingOtaResponse();
        Agent_TrySendPendingBrandUpdateResponse();
        Agent_TrySendPendingBatteryUpdate();
    }
}


/**
 * @brief Create a topic object
 * 
 * @param con_inf 
 * @return topic_mqtt 
 */
topic_mqtt create_topic(connected_inf con_inf)
{
    topic_mqtt topic;
    memset(&topic, 0, sizeof(topic));

    /* Device -> CSE request */
    snprintf(topic.Pub_req, sizeof(topic.Pub_req),
             "/oneM2M/req/%s/in-cse/json", con_inf.device_id);

    /* ACK for Device -> CSE request */
    snprintf(topic.Sub_Resp, sizeof(topic.Sub_Resp),
             "/oneM2M/resp/%s/in-cse/json", con_inf.device_id);

    /* CSE -> Device command request */
    snprintf(topic.Sub_req, sizeof(topic.Sub_req),
             "/oneM2M/req/in-cse/%s/json", con_inf.device_id);

    /* Device -> CSE response to command */
    snprintf(topic.Pub_Resp, sizeof(topic.Pub_Resp),
             "/oneM2M/resp/in-cse/%s/json", con_inf.device_id);

    return topic;
}

/**
 * @brief Handle incoming OneM2M messages, match with pending requests, update state, and extract command details for notifications
 * 
 * @param payload 
 * @return int 
 */
int Agent_HandleOneM2MMessage(const char *payload)
{
    if (!payload) return -1;

    cJSON *root = cJSON_Parse(payload);
    if (!root) return -2;

    int rsc_value = -1;
    cJSON *rsc = cJSON_GetObjectItem(root, "rsc");
    if (cJSON_IsNumber(rsc)) {
        rsc_value = (int)rsc->valuedouble;
    } else if (cJSON_IsString(rsc) && rsc->valuestring) {
        rsc_value = atoi(rsc->valuestring);
    }

    cJSON *rqi = cJSON_GetObjectItem(root, "rqi");
    const char *rqi_value = Agent_JsonString(rqi);
    if (rqi_value && rqi_value[0] != '\0') {
        strncpy(g_last_cmd.rqi, rqi_value, sizeof(g_last_cmd.rqi) - 1);
        g_last_cmd.rqi[sizeof(g_last_cmd.rqi) - 1] = '\0';
    } else {
        g_last_cmd.rqi[0] = '\0';
    }
    cJSON *pc = cJSON_GetObjectItem(root, "pc");
    cJSON *m2m_ae = pc ? cJSON_GetObjectItem(pc, "m2m:ae") : NULL;
    cJSON *m2m_cnt = pc ? cJSON_GetObjectItem(pc, "m2m:cnt") : NULL;
    cJSON *m2m_sub = pc ? cJSON_GetObjectItem(pc, "m2m:sub") : NULL;

    if ((rsc_value == 2001 || rsc_value == 4105) && rqi_value) 
    {
        if (requestIds.aeid[0] && strcmp(rqi_value, requestIds.aeid) == 0) 
        {
            const cJSON *j_aei = m2m_ae ? cJSON_GetObjectItem(m2m_ae, "aei") : NULL;
            const char *aeid = Agent_JsonString(j_aei);

            if (aeid && aeid[0] != '\0') 
            {
                PlatformMessenger_Update_AEID(aeid);
                ESP_LOGI(TAG, "AE-ID ready: %s", deviceConfig.aeid_info);
            } 
            else 
            {
                ESP_LOGI(TAG, "AE-ID missing in response; requesting AE-ID retrieval");
                int ret = Agent_BuildAndEnqueueWithTrace(PlatformMessenger_Request_Get_AEID, g_agent_iot_ctx.pub_req, "Request getback AE-ID");
                if (ret != 0) {
                    ESP_LOGE(TAG, "Failed to enqueue AE-ID retrieval request, ret=%d", ret);
                }
                
                cJSON_Delete(root);
                return 0;
            }
        }

        if (requestIds.container.platform[0] && strcmp(rqi_value, requestIds.container.platform) == 0) 
        {
            if (m2m_cnt || rsc_value == 4105) {
                g_agent_iot_ctx.platform_cnt_done = 1;
                g_agent_iot_ctx.platform_cnt_req_sent = 0;
                ESP_LOGI(TAG, "Platform container ready");
            }
            cJSON_Delete(root);
            return 0;
        }

        if (requestIds.subscription.platform[0] && strcmp(rqi_value, requestIds.subscription.platform) == 0)
        {
            if (m2m_sub)
            {
                PlatformMessenger_Handle_Subscription_Response(m2m_sub, true);
                PlatformMessenger_Store_Last_Rqi(rqi_value);
            }
            else if (rsc_value == 4105)
            {
                ESP_LOGI(TAG, "Platform subscription already exists; retrieving its RI");
                int ret = Agent_BuildAndEnqueueWithTrace(PlatformMessenger_Request_Get_Subscription_Platform, g_agent_iot_ctx.pub_req, "Request getback platform subscription RI");
                if (ret != 0) {
                    ESP_LOGE(TAG, "Failed to enqueue platform subscription retrieval, ret=%d", ret);
                }
            }
            g_agent_iot_ctx.platform_sub_done = 1;
            g_agent_iot_ctx.platform_sub_req_sent = 0;
            ESP_LOGI(TAG, "Platform subscription ready");
            cJSON_Delete(root);
            return 0;
        }

        if (requestIds.container.application[0] && strcmp(rqi_value, requestIds.container.application) == 0) 
        {
            if (m2m_cnt || rsc_value == 4105) 
            {
                g_agent_iot_ctx.app_cnt_done = 1;
                g_agent_iot_ctx.app_cnt_req_sent = 0;
                ESP_LOGI(TAG, "Application container ready");
            }
            cJSON_Delete(root);
            return 0;
        }

        if (requestIds.subscription.application[0] && strcmp(rqi_value, requestIds.subscription.application) == 0)
        {
            if (m2m_sub)
            {
                PlatformMessenger_Handle_Subscription_Response(m2m_sub, false);
                PlatformMessenger_Store_Last_Rqi(rqi_value);
            }
            else if (rsc_value == 4105)
            {
                ESP_LOGI(TAG, "Application subscription already exists; retrieving its RI");
                int ret = Agent_BuildAndEnqueueWithTrace(PlatformMessenger_Request_Get_Subscription_Application, g_agent_iot_ctx.pub_req, "Request getback application subscription RI");
                if (ret != 0) {
                    ESP_LOGE(TAG, "Failed to enqueue application subscription retrieval, ret=%d", ret);
                }
            }
            g_agent_iot_ctx.app_sub_done = 1;
            g_agent_iot_ctx.app_sub_req_sent = 0;
            ESP_LOGI(TAG, "Application subscription ready");
            cJSON_Delete(root);
            return 0;
        }

        if (requestIds.container.telemetry[0] && strcmp(rqi_value, requestIds.container.telemetry) == 0) {

            if (m2m_cnt || rsc_value == 4105) 
            {
                g_agent_iot_ctx.telemetry_cnt_done = 1;
                g_agent_iot_ctx.telemetry_cnt_req_sent = 0;
                ESP_LOGI(TAG, "Telemetry container ready");
            }
            cJSON_Delete(root);
            return 0;
        }

        if (requestIds.deviceStatus[0] && strcmp(rqi_value, requestIds.deviceStatus) == 0) {
            const char *persist_aeid = deviceConfig.aeid_info[0] != '\0'
                                     ? deviceConfig.aeid_info
                                     : deviceConfig.device_ID;

            ESP_LOGI(TAG, "Connected status content-instance acknowledged");
            if (g_agent_iot_ctx.connected_ack_processed) {
                ESP_LOGI(TAG, "Connected ACK already processed, skip duplicate (rqi=%s)", rqi_value);
                cJSON_Delete(root);
                return 0;
            }
            g_agent_iot_ctx.connected_ack_processed = 1;
        app_process_pairing_link_succeeded();

        led_task_post(LED_EVT_APP_CONNECTED);
        if(g_data_login.resetFactory == 1 && app_process_take_reconnect_announce())
        {
            app_process_post_voice_file(NO7);
            ESP_LOGI(TAG, "Playing connected sound ");
        }
        else
        {
            ESP_LOGI(TAG, " No Play connected sound ");
        }
        PlatformMessenger_Update_AEID(persist_aeid);
        get_data_login();
        bool login_dirty = (g_data_login.resetFactory != 1) ||
                           (strcmp(g_data_login.networkMode, "1") != 0);
        /* WiFi-only board: network mode is always "1" (WiFi). */
        strcpy(g_data_login.networkMode, "1");
        /* Registration handshake fully acknowledged: mark provisioned so the
         * next boot can skip the HTTP token request and go straight to MQTT. */
        g_data_login.resetFactory = 1;
        if (!login_dirty) {
            ESP_LOGI(TAG, "dataLogin already provisioned, skip rewrite");
        } else if (update_data_login(&g_data_login) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to save wifi credentials to dataLogin");
        } else {
            ESP_LOGI(TAG, "Saved wifi credentials to dataLogin: SSID=%s", g_data_login.ssid);
        }
            cJSON_Delete(root);
            return 0;
        }
        if (requestIds.deviceTelemetry[0] && strcmp(rqi_value, requestIds.deviceTelemetry) == 0) {
            ESP_LOGI(TAG, "Telemetry content-instance acknowledged");
            cJSON_Delete(root);
            return 0;
        }

        if (requestIds.contentInstance[0] && strcmp(rqi_value, requestIds.contentInstance) == 0) {
            ESP_LOGI(TAG, "Application content-instance acknowledged");
            cJSON_Delete(root);
            return 0;
        }
    }

    /* Handle retrieval responses (rsc=2000) for requests such as AE retrieval (getback) */
    if (rsc_value == 2000 && rqi_value) {
        if (requestIds.aeid[0] && strcmp(rqi_value, requestIds.aeid) == 0) {
            /* server returned AE resource via retrieve (get) - extract aei */
            const cJSON *j_aei = m2m_ae ? cJSON_GetObjectItem(m2m_ae, "aei") : NULL;
            const char *aeid = Agent_JsonString(j_aei);
            if (aeid && aeid[0] != '\0') {
                PlatformMessenger_Update_AEID(aeid);
                ESP_LOGI(TAG, "AE-ID ready (retrieved): %s", deviceConfig.aeid_info);
            } else {
                ESP_LOGE(TAG, "AE retrieval response did not include 'aei'");
            }
            cJSON_Delete(root);
            return 0;
        }

        if (requestIds.subscription.platform_retrieve[0] && strcmp(rqi_value, requestIds.subscription.platform_retrieve) == 0) {
            if (m2m_sub) {
                PlatformMessenger_Handle_Subscription_Response(m2m_sub, true);
                PlatformMessenger_Store_Last_Rqi(rqi_value);
                ESP_LOGI(TAG, "Platform subscription RI ready (retrieved): %s", deviceConfig.ri_platform);
            } else {
                ESP_LOGE(TAG, "Platform subscription retrieval response missing m2m:sub");
            }
            cJSON_Delete(root);
            return 0;
        }

        if (requestIds.subscription.application_retrieve[0] && strcmp(rqi_value, requestIds.subscription.application_retrieve) == 0) {
            if (m2m_sub) {
                PlatformMessenger_Handle_Subscription_Response(m2m_sub, false);
                PlatformMessenger_Store_Last_Rqi(rqi_value);
                ESP_LOGI(TAG, "Application subscription RI ready (retrieved): %s", deviceConfig.ri_application);
            } else {
                ESP_LOGE(TAG, "Application subscription retrieval response missing m2m:sub");
            }
            cJSON_Delete(root);
            return 0;
        }
    }

    Agent_SendNotificationAck(payload);

    if (pc && Agent_HandleMatchedNotification(cJSON_GetObjectItem(pc, "m2m:sgn"))) 
    {
        
        cJSON_Delete(root);
        return 0;
    }

    if (Agent_HandleMatchedNotification(cJSON_GetObjectItem(root, "m2m:sgn"))) {
        // Agent_SendNotificationAck(payload);
        cJSON_Delete(root);
        return 0;
    }

    cJSON_Delete(root);
    return 0;
}


/**
 * @brief Extract transferAmount (as string) and copy a representative payload
 *        fragment into `payload_trans` when available.
 *
 * This replaces the previous two-function flow. It attempts to find a
 * `transferAmount` field in the provided JSON (or nested JSON structures
 * commonly used by the oneM2M payload), writes the numeric/string value
 * into `output` and copies a helpful `payload_trans` when found.
 *
 * Returns: positive length of `output` on success, 0 when not found,
 * -1 on invalid arguments.
 */
static int Get_Transaction (const char *json_payload,
                     char *output,
                     char *payload_trans,
                     size_t output_size,
                     size_t payload_trans_size)
{
    if (!json_payload || !output || output_size == 0) {
        return -1;
    }

    output[0] = '\0';
    if (payload_trans && payload_trans_size > 0) payload_trans[0] = '\0';

    /* Try parsing with cJSON first */
    cJSON *root = cJSON_Parse(json_payload);
    if (root) {
        const cJSON *j_amount = cJSON_GetObjectItemCaseSensitive(root, "transferAmount");
        if (j_amount) {
            if (cJSON_IsNumber(j_amount)) {
                long long val = (long long)j_amount->valuedouble;
                int n = snprintf(output, output_size, "%lld", (long long)val);
                if (payload_trans && payload_trans_size > 0 && payload_trans[0] == '\0') {
                    coppy_string(payload_trans, payload_trans_size, json_payload);
                }
                // Add_New_Transaction(payload_trans);
                ESP_LOGI(TAG_MQTT, "Parsed transferAmount as number: %lld -> \"%s\"", val, output);
                cJSON_Delete(root);
                if (n < 0) return -1;
                if ((size_t)n >= output_size) return (int)strlen(output);
                return n;
            } else if (cJSON_IsString(j_amount) && j_amount->valuestring) {
                size_t len = strlen(j_amount->valuestring);
                if (len >= output_size) {
                    strncpy(output, j_amount->valuestring, output_size - 1);
                    output[output_size - 1] = '\0';
                    if (payload_trans && payload_trans_size > 0 && payload_trans[0] == '\0') {
                        coppy_string(payload_trans, payload_trans_size, json_payload);
                    }
                    cJSON_Delete(root);
                    return (int)strlen(output);
                }
                strcpy(output, j_amount->valuestring);
                if (payload_trans && payload_trans_size > 0 && payload_trans[0] == '\0') {
                    coppy_string(payload_trans, payload_trans_size, json_payload);
                }
                ESP_LOGI(TAG_MQTT, "Parsed transferAmount as string: %s -> \"%s\"", j_amount->valuestring, output);
                cJSON_Delete(root);
                return (int)len;
            }
        } else {
            /* Attempt to extract first element from dataMessage array if present */
            const cJSON *data_message = cJSON_GetObjectItemCaseSensitive(root, "dataMessage");
            if (data_message && cJSON_IsArray(data_message)) {
                const cJSON *first = cJSON_GetArrayItem(data_message, 0);
                if (first) {
                    char *first_str = cJSON_PrintUnformatted((cJSON *)first);
                    if (first_str) {
                        if (payload_trans && payload_trans_size > 0 && payload_trans[0] == '\0') {
                            coppy_string(payload_trans, payload_trans_size, first_str);
                        }
                        if (strcmp(first_str, json_payload) != 0) {
                            int nested_len = Get_Transaction(first_str, output, payload_trans, output_size, payload_trans_size);
                            cJSON_free(first_str);
                            /* Chi giai phong root khi THUC SU thoat ham. Ban cu
                             * xoa root ngay tai day roi van chay tiep xuong cac
                             * nhanh duoi khi nested_len <= 0 - doc tren vung da
                             * free, va cuoi ham free them mot lan nua. */
                            if (nested_len > 0) {
                                cJSON_Delete(root);
                                return nested_len;
                            }
                        } else {
                            cJSON_free(first_str);
                        }
                    }
                }
            }

            /* dataMessage la OBJECT (schema playSpeaker dang dung): object giao
             * dich that su nam o dataMessage.properties.data.
             *
             * Truoc day chi co nhanh dataMessage-la-ARRAY ngay tren, nen voi
             * schema nay ham khong bao gio di sau duoc; no roi thang xuong
             * nhanh strstr("transferAmount") o cuoi va ghi CA command document
             * vao payload_trans. Hau qua o playSpeaker:
             *  - push_transactionsTobuffer() chi doc field o ROOT nen mat sach
             *    id/bankBrandName/accountNumber/transactionDate/referenceCode;
             *  - command document thuong dai hon payload_trans[1024] nen bi
             *    coppy_string() cat cut -> cJSON_Parse() tra NULL -> giao dich
             *    KHONG duoc luu, bam FUNC ra giao dich cu.
             * Xuong tan object giao dich thi payload_trans dung bang chinh no. */
            const cJSON *dm_props = (data_message && cJSON_IsObject(data_message))
                                  ? cJSON_GetObjectItemCaseSensitive(data_message, "properties")
                                  : NULL;
            const cJSON *dm_data = (dm_props && cJSON_IsObject(dm_props))
                                 ? cJSON_GetObjectItemCaseSensitive(dm_props, "data")
                                 : NULL;
            if (dm_data && cJSON_IsObject(dm_data)) {
                char *obj_str = cJSON_PrintUnformatted((cJSON *)dm_data);
                if (obj_str) {
                    int nested_len = Get_Transaction(obj_str, output, payload_trans,
                                                     output_size, payload_trans_size);
                    cJSON_free(obj_str);
                    if (nested_len > 0) {
                        cJSON_Delete(root);
                        return nested_len;
                    }
                }
            } else if (dm_data && cJSON_IsString(dm_data) && dm_data->valuestring &&
                       dm_data->valuestring[0] != '\0' &&
                       strcmp(dm_data->valuestring, json_payload) != 0) {
                int nested_len = Get_Transaction(dm_data->valuestring, output, payload_trans,
                                                 output_size, payload_trans_size);
                if (nested_len > 0) {
                    cJSON_Delete(root);
                    return nested_len;
                }
            }

            /* If there's a stringified `data` field, try parsing it */
            const cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
            if (data && cJSON_IsString(data) && data->valuestring && data->valuestring[0] != '\0') {
                cJSON *data_root = cJSON_Parse(data->valuestring);
                if (data_root) {
                    /* Mot duong ra duy nhat cho data_root/root. Ban cu xoa ca
                     * hai o giua khoi roi van chay tiep khi nested_len <= 0:
                     * strcmp(data->valuestring...) ngay duoi doc tren root da
                     * free, va data_root bi free toi ba lan tren duong roi
                     * xuong. Day la duong di cua chinh ban tin playSpeaker. */
                    int nested_len = 0;
                    const cJSON *dm = cJSON_GetObjectItemCaseSensitive(data_root, "dataMessage");
                    if (dm && cJSON_IsArray(dm)) {
                        const cJSON *first = cJSON_GetArrayItem(dm, 0);
                        if (first) {
                            char *first_str = cJSON_PrintUnformatted((cJSON *)first);
                            if (first_str) {
                                if (payload_trans && payload_trans_size > 0 && payload_trans[0] == '\0') {
                                    coppy_string(payload_trans, payload_trans_size, first_str);
                                }
                                nested_len = Get_Transaction(first_str, output, payload_trans, output_size, payload_trans_size);
                                cJSON_free(first_str);
                            }
                        }
                    }

                    /* data->valuestring thuoc ve root chu khong phai data_root,
                     * nen van doc duoc sau khi data_root bi xoa - nhung cu doc
                     * truoc cho ro rang. */
                    if (nested_len <= 0 && strcmp(data->valuestring, json_payload) != 0) {
                        if (payload_trans && payload_trans_size > 0 && payload_trans[0] == '\0') {
                            coppy_string(payload_trans, payload_trans_size, data->valuestring);
                        }
                        nested_len = Get_Transaction(data->valuestring, output, payload_trans, output_size, payload_trans_size);
                    }

                    cJSON_Delete(data_root);
                    if (nested_len > 0) {
                        cJSON_Delete(root);
                        return nested_len;
                    }
                }
            }

            /* Check oneM2M wrapped `con` */
            const cJSON *pc = cJSON_GetObjectItemCaseSensitive(root, "pc");
            const cJSON *m2m_sgn = (pc && cJSON_IsObject(pc)) ? cJSON_GetObjectItemCaseSensitive(pc, "m2m:sgn") : cJSON_GetObjectItemCaseSensitive(root, "m2m:sgn");
            const cJSON *nev = (m2m_sgn && cJSON_IsObject(m2m_sgn)) ? cJSON_GetObjectItemCaseSensitive(m2m_sgn, "nev") : NULL;
            const cJSON *rep = (nev && cJSON_IsObject(nev)) ? cJSON_GetObjectItemCaseSensitive(nev, "rep") : NULL;
            const cJSON *m2m_cin = (rep && cJSON_IsObject(rep)) ? cJSON_GetObjectItemCaseSensitive(rep, "m2m:cin") : NULL;
            const cJSON *con = (m2m_cin && cJSON_IsObject(m2m_cin)) ? cJSON_GetObjectItemCaseSensitive(m2m_cin, "con") : NULL;
            if (con && cJSON_IsString(con) && con->valuestring && con->valuestring[0] != '\0') {
                if (strcmp(con->valuestring, json_payload) != 0) {
                    if (payload_trans && payload_trans_size > 0 && payload_trans[0] == '\0') {
                        coppy_string(payload_trans, payload_trans_size, con->valuestring);
                    }
                    size_t con_len = strlen(con->valuestring);
                    size_t con_preview_len = (con_len > 240U) ? 240U : con_len;
                    ESP_LOGI(TAG_MQTT,
                             "Con -> Value(len=%u) %.*s%s",
                             (unsigned)con_len,
                             (int)con_preview_len,
                             con->valuestring,
                             (con_len > con_preview_len) ? "..." : "");
                    int nested_len = Get_Transaction(con->valuestring, output, payload_trans, output_size, payload_trans_size);
                    if (nested_len > 0) {
                        cJSON_Delete(root);
                        return nested_len;
                    }
                }
            }
        }
        cJSON_Delete(root);
    }

    /* Fallback: simple text-based search for "transferAmount" and parse digits */
    const char *p = strstr(json_payload, "transferAmount");
    if (!p) {
        return 0; /* not found */
    }
    p = strchr(p, ':');
    if (!p) return 0;
    p++; /* skip ':' */

    while (*p && isspace((unsigned char)*p)) p++;
    if (*p == '"') p++;

    char tmp[64];
    size_t ti = 0;
    while (*p && ti + 1 < sizeof(tmp)) {
        if (isdigit((unsigned char)*p) || *p == '-' || *p == '+' || *p == '.') {
            tmp[ti++] = *p++;
            continue;
        }
        if (*p == ',') { p++; continue; }
        break;
    }
    tmp[ti] = '\0';

    if (ti == 0) return 0;
    if (strlen(tmp) >= output_size) {
        strncpy(output, tmp, output_size - 1);
        output[output_size - 1] = '\0';
        if (payload_trans && payload_trans_size > 0 && payload_trans[0] == '\0') {
            coppy_string(payload_trans, payload_trans_size, json_payload);
        }
        return (int)strlen(output);
    }
    strcpy(output, tmp);
    if (payload_trans && payload_trans_size > 0 && payload_trans[0] == '\0') {
        coppy_string(payload_trans, payload_trans_size, json_payload);
    }
    return (int)strlen(output);
}

void coppy_string(char *dst, size_t dst_size, const char *src)
{
    if (!dst || dst_size == 0) {
        return;
    }

    if (!src) {
        dst[0] = '\0';
        return;
    }

    strncpy(dst, src, dst_size - 1);
    dst[dst_size - 1] = '\0';
}

int Send_Message_RemoveDecivce(void)
{
    char content[JSON_BUFFER_SIZE] = {0};
    char envelope[JSON_BUFFER_SIZE] = {0};

    /* Build inner data payload for removePaymentSpeaker */
    if (PlatformMessenger_Build_Data_RemovePaymentSpeaker(content, sizeof(content)) < 0) {
        ESP_LOGE(TAG, "Send_Message_RemoveDecivce: failed to build remove payload");
        return -1;
    }

    /* Wrap into a content-instance envelope (telemetry container used by legacy code) */
    if (PlatformMessenger_Send_Content_Instance_Telemetry(content, NULL, envelope, sizeof(envelope)) < 0) {
        ESP_LOGE(TAG, "Send_Message_RemoveDecivce: failed to build content-instance envelope");
        return -2;
    }

    if (g_agent_iot_ctx.pub_req[0] == '\0') {
        ESP_LOGE(TAG, "Send_Message_RemoveDecivce: pub_req topic not configured");
        return -3;
    }

    int pub_ret = my_mqtt_pub(g_agent_iot_ctx.pub_req, envelope);
    if (pub_ret < 0) {
        ESP_LOGE(TAG, "Send_Message_RemoveDecivce: publish failed %d topic=%s", pub_ret, g_agent_iot_ctx.pub_req);
        return -4;
    }

    Agent_Mark_Local_Remove_Echo_Pending();
    ESP_LOGI(TAG, "Published remove-payment message to %s: %s", g_agent_iot_ctx.pub_req, envelope);
    return 0;
}



