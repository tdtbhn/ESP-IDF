#include "nvs_flash.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_err.h"
#include "esp_netif.h"
#include "esp_netif_ip_addr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"

#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdio.h>
#include "audio_mem.h"
#include "spiffs_stream.h"
#include "periph_spiffs.h"
#include <sys/stat.h>
#include <sys/types.h>
#include "soundbox_app.h"
#include "factory.h"
#include "board_def.h"
#include "battery_charger.h"
#include "esp_wifi.h"
#include "dev_info.h"
#include "cJSON.h"

#include "esp_log.h"
#include "esp_spiffs.h"
#include "cJSON.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <errno.h>
#include "mbedtls/md5.h"
#include "soundbox_audio_res.h"
#include "soundbox_function.h"
#include "mqtt_ctrl.h"
#include "zlib.h"
#include "unzip.h"
#include "esp_mac.h"
#include "esp_http_client.h"
#include "mbedtls/md5.h"
#include "audio_player.h"

static const char *TAG = "SOUNDBOX_FUNCTION";
void print_spiffs_directory(const char *base_path);
static void ensure_parent_dir(const char *path)
{
    if (!path) return;
    const char *slash = strrchr(path, '/');
    if (!slash || slash == path) return;
    char dir[256];
    size_t len = slash - path;
    if (len >= sizeof(dir)) len = sizeof(dir) - 1;
    memcpy(dir, path, len);
    dir[len] = '\0';
    mkdir(dir, 0775);
}

static esp_err_t copy_file_replace(const char *src, const char *dst)
{
    if (!src || !dst) return ESP_ERR_INVALID_ARG;
    FILE *fsrc = fopen(src, "rb");
    if (!fsrc) return ESP_FAIL;
    ensure_parent_dir(dst);
    FILE *fdst = fopen(dst, "wb");
    if (!fdst) { fclose(fsrc); return ESP_FAIL; }
    char *buf = malloc(1024);
    if (!buf) { fclose(fsrc); fclose(fdst); return ESP_FAIL; }
    size_t r;
    while ((r = fread(buf, 1, sizeof(buf), fsrc)) > 0) {
        if (fwrite(buf, 1, r, fdst) != r) { fclose(fsrc); fclose(fdst); break; }
    }
    fclose(fsrc);
    fclose(fdst);
    free(buf);
    return ESP_OK;
}

static esp_err_t download_file_verify(const char *url, const char *dest_path, const char *expected_md5)
{
    if (!url || !dest_path) return ESP_ERR_INVALID_ARG;

    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 30000,
        .disable_auto_redirect = false,
    };

    extern esp_err_t esp_crt_bundle_attach(void *conf);
    // Use the embedded server/root cert that the user provided in soundbox_certs.h
    cfg.use_global_ca_store = false;
    cfg.skip_cert_common_name_check = true, // Skip certificate common name check
    cfg.crt_bundle_attach = esp_crt_bundle_attach,
    cfg.client_cert_pem = NULL;
    cfg.client_key_pem = NULL;
    cfg.cert_pem = NULL;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return ESP_FAIL;

    esp_err_t open_ret = esp_http_client_open(client, 0);
    if (open_ret != ESP_OK) {
        ESP_LOGW(TAG, "esp_http_client_open failed (0x%x) for %s", open_ret, url);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    // Fetch headers so we can log status/length and catch early HTTP errors
    esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status < 200 || status >= 300) {
        ESP_LOGW(TAG, "http status=%d for %s", status, url);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    // Download to temp file first
    char tmp_path[512]; snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", dest_path);
    ensure_parent_dir(dest_path);
    FILE *f = fopen(tmp_path, "wb");
    if (!f) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    mbedtls_md5_context md5_ctx;
    unsigned char md5sum[16];
    mbedtls_md5_init(&md5_ctx);
    mbedtls_md5_starts(&md5_ctx);

    const int BUF = 1024; char buf[BUF]; int r; int total = 0;
    esp_err_t ret = ESP_FAIL;
    while ((r = esp_http_client_read(client, buf, BUF)) > 0) {
        if (fwrite(buf, 1, r, f) != (size_t)r) {
            ESP_LOGW(TAG, "write to temp file failed");
            goto cleanup;
        }
        mbedtls_md5_update(&md5_ctx, (unsigned char*)buf, r);
        total += r;
    }
    if (r < 0) {
        ESP_LOGW(TAG, "http read error: %d", r);
        goto cleanup;
    }
    if (total == 0) {
        ESP_LOGW(TAG, "downloaded 0 bytes (status=%d)", status);
        goto cleanup;
    }

    mbedtls_md5_finish(&md5_ctx, md5sum);
    mbedtls_md5_free(&md5_ctx);

    // close file and http
    fclose(f); f = NULL;
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    // verify md5 if provided
    if (expected_md5 && expected_md5[0]) {
        char got[33]; for (int i = 0; i < 16; i++) sprintf(got + i*2, "%02x", md5sum[i]); got[32] = '\0';
        if (strcasecmp(got, expected_md5) != 0) {
            ESP_LOGW(TAG, "md5 mismatch: got=%s expect=%s", got, expected_md5);
            // remove temp file
            remove(tmp_path);
            return ESP_FAIL;
        }
    }

    // atomically replace destination
    // remove dest if exists (rename may overwrite on some FS, but be explicit)
    if (access(dest_path, F_OK) == 0) {
        remove(dest_path);
    }
    if (rename(tmp_path, dest_path) != 0) {
        int err = errno;
        ESP_LOGW(TAG, "rename temp to dest failed (errno=%d)", err);
        // SPIFFS can occasionally EIO on rename; fall back to copy + remove temp
            if (copy_file_replace(tmp_path, dest_path) == ESP_OK) {
                remove(tmp_path);
                return ESP_OK;
            }
        remove(tmp_path);
        return ESP_FAIL;
    }

    return ESP_OK;

cleanup:
    if (f) { fclose(f); remove(tmp_path); }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ret;
}

// Download job queue
typedef struct {
    char url[256];
    char dest[256];
    char md5[64];
    char req[64];
    char command[32];
    uint8_t mode;
    uint8_t priority;
} download_job_t;

static QueueHandle_t s_download_q = NULL;

static void download_worker_start(void* ctx)
{
    if (!s_download_q) return;
    download_job_t job;
    while (1) {
        if (xQueueReceive(s_download_q, &job, portMAX_DELAY) == pdTRUE) {
            esp_err_t r = download_file_verify(job.url[0] ? job.url : NULL, job.dest, job.md5[0] ? job.md5 : NULL);
            if (r == ESP_OK) {
                if(job.mode == 1){
                    if(job.priority == 2){audio_player_play_async_stoppable(job.dest, true);}
                    else {audio_player_play_async(job.dest, true);}
                }
                _report_result(job.req, _get_device_sn(), (uint64_t)time(NULL), true);
            } else {
                _report_result(job.req, _get_device_sn(), (uint64_t)time(NULL), false);
            }
        }
    }
}

void download_worker_create(void)
{
    if (s_download_q) return;
    s_download_q = xQueueCreate(8, sizeof(download_job_t));
    if (!s_download_q) return;
    xTaskCreate(download_worker_start, "dl_worker", 8192, NULL, 5, NULL);
}

static char* convert_audio_filename(char* filename)
{
    // 安全检查
    if (filename == NULL) {
        return NULL;
    }

    // 查找第一个点
    char* first_dot = strchr(filename, '.');

    // 如果找到第一个点，将其替换为斜杠
    if (first_dot != NULL) {
        *first_dot = '/';
    }

    return filename;
}

// Parsing and handling function called from process_task
// Now accepts parsed `content` and metadata to avoid reparsing.
void soundbox_handle_cmd_message(void *content, const char *request_id, const char *command, int mode, int priority)
{
    if (!content || !request_id || !command) return;
    cJSON *ad_url = NULL;
    char *url = NULL;
    cJSON *file_info = cJSON_GetObjectItem((cJSON *)content, "file_info");
    const char *file_name = NULL;
    const char *md5 = NULL;
    if (file_info) {
        if(!strcmp(command,"ad_voice")){
            ad_url = cJSON_GetObjectItem((cJSON *)content, "ad_url");
            url = ad_url && cJSON_IsString(ad_url) ? ad_url->valuestring : NULL;
        }else if(!strcmp(command,"noti_voice")){
            ad_url = cJSON_GetObjectItem((cJSON *)content, "noti_voice");
            url = ad_url && cJSON_IsString(ad_url) ? ad_url->valuestring : NULL;
        }else if(!strcmp(command,"push_welcome")){
            ad_url = cJSON_GetObjectItem((cJSON *)content, "push_welcome");
            url = ad_url && cJSON_IsString(ad_url) ? ad_url->valuestring : NULL;
        }else if(!strcmp(command,"push_off")){
            ad_url = cJSON_GetObjectItem((cJSON *)content, "push_off");
            url = ad_url && cJSON_IsString(ad_url) ? ad_url->valuestring : NULL;
        }
        if(url == NULL && (strcmp(command,"play_sound"))){
            return;
        }

        cJSON *fn = cJSON_GetObjectItem(file_info, "file_name");
        cJSON *m = cJSON_GetObjectItem(file_info, "md5");
        if (fn && cJSON_IsString(fn)) file_name = fn->valuestring;
        if (m && cJSON_IsString(m)) md5 = m->valuestring;
    }
    if (!file_name) return;

    mkdir("/spiffs/ads", 0775);
    char dest[256];
    if(!strcmp(command,"push_off") || !strcmp(command,"push_welcome") || !strcmp(command,"play_sound")){
        snprintf(dest, sizeof(dest), "/spiffs/resource/%s", file_name+1);
        convert_audio_filename(dest);
    }else if(!strcmp(command,"ad_voice")){
        snprintf(dest, sizeof(dest), "/spiffs/ads/ad_voice.mp3");
    }else if(!strcmp(command,"noti_voice")){
        snprintf(dest, sizeof(dest), "/spiffs/ads/noti_voice.mp3");
    }else{
        snprintf(dest, sizeof(dest), "/spiffs/ads/%s", file_name);
    }

    ESP_LOGW(TAG, "file_name = %s[%d][%d]", dest,mode,priority);

    if (mode == 2) {
        // play from device if file exists and has non-zero size
        struct stat st;
        if (stat(dest, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
            ESP_LOGW(TAG, "file_name2 = %s size=%ld [%d][%d]", dest, (long)st.st_size, mode, priority);
            if(priority == 2){audio_player_play_async_stoppable(dest, true);}
            else {audio_player_play_async(dest, true);}
            _report_result((char*)request_id, _get_device_sn(), (uint64_t)time(NULL), true);
        } else {
            ESP_LOGW(TAG, "file not found or empty: %s", dest);
            _report_result((char*)request_id, _get_device_sn(), (uint64_t)time(NULL), false);
        }
        return;
    }

    if (mode == 3 || mode == 1) {
        // enqueue download job to worker
        if (!s_download_q) download_worker_create();
        if (s_download_q) {
            download_job_t job = {0};
            job.mode = mode;
            job.priority = priority;
            strncpy(job.url, url ? url : "", sizeof(job.url)-1);
            strncpy(job.dest, dest, sizeof(job.dest)-1);
            strncpy(job.md5, md5 ? md5 : "", sizeof(job.md5)-1);
            strncpy(job.req, request_id, sizeof(job.req)-1);
            strncpy(job.command, command, sizeof(job.command)-1);
            xQueueSend(s_download_q, &job, 0);
        }
        return;
    }
}

extern void mqtt_to_queue_raw_menoy(int id, uint64_t money, int len, const char *payload,
                                    const char *bank_bin, const char *prefix_sound);

static bool _get_biz_type_ret_code(char *json, uint32_t *res)
{
    cJSON *root = NULL, *item = NULL;

    root = cJSON_Parse(json);
    if (!root) {
        ESP_LOGE(TAG, "biz_type Invalid format: [%s]", cJSON_GetErrorPtr());
        return false;
    }

    int json_item_num = cJSON_GetArraySize(root);
    ESP_LOGI(TAG, "biz_type JSON Items:%d", json_item_num);

    item = cJSON_GetObjectItem(root, "biz_type");
    if (item) {
        ESP_LOGW(TAG, "ssid:%s", item->valuestring);
        if (strlen(item->valuestring) > 0) {
            *res = atoi(item->valuestring);
        }
    }
    cJSON_Delete(root);

    return true;
}

static bool _get_broadcast_type_ret_code(char *json, uint8_t *res)
{
    cJSON *root = NULL, *item = NULL;

    root = cJSON_Parse(json);
    if (!root) {
        ESP_LOGE(TAG, " broadcast_type Invalid format: [%s]", cJSON_GetErrorPtr());
        return false;
    }

    int json_item_num = cJSON_GetArraySize(root);
    ESP_LOGI(TAG, "broadcast_type JSON Items:%d", json_item_num);

    item = cJSON_GetObjectItem(root, "broadcast_type");
    if (item) {
        ESP_LOGW(TAG, "ssid:%s", item->valuestring);
        if (strlen(item->valuestring) > 0) {
            *res = atoi(item->valuestring);
        }
    }
    cJSON_Delete(root);

    return true;
}

static bool _get_money_ret_code(char *json, uint64_t *res)
{
    cJSON *root = NULL, *item = NULL;

    root = cJSON_Parse(json);
    if (!root) {
        ESP_LOGE(TAG, " money Invalid format: [%s]", cJSON_GetErrorPtr());
        return false;
    }

    int json_item_num = cJSON_GetArraySize(root);
    ESP_LOGI(TAG, "money JSON Items:%d", json_item_num);

    item = cJSON_GetObjectItem(root, "money");
    if (item) {
        ESP_LOGW(TAG, "ssid:%s", item->valuestring);
        if (strlen(item->valuestring) > 0) {
            *res = atoll(item->valuestring);
        }
    }
    cJSON_Delete(root);

    return true;
}


static bool _get_seccode_ret_code(char *json, uint64_t *res, int *len)
{
    cJSON *root = NULL, *item = NULL;

    root = cJSON_Parse(json);
    if (!root) {
        ESP_LOGE(TAG, " seccode Invalid format: [%s]", cJSON_GetErrorPtr());
        return false;
    }

    int json_item_num = cJSON_GetArraySize(root);
    ESP_LOGI(TAG, "seccode JSON Items:%d", json_item_num);

    item = cJSON_GetObjectItem(root, "money");
    if (item) {
        int32_t ssid_len = strlen(item->valuestring);
        *len = ssid_len;
        ESP_LOGW(TAG, "ssid:%s", item->valuestring);
        if(ssid_len <= 6 && ssid_len >= 4) {
            *res = atoll(item->valuestring);
        }else{
            cJSON_Delete(root);
            return false;
        }
    }
    cJSON_Delete(root);

    return true;
}

int32_t mqtt_message_raw(void *pClient, char *message, void *pUserData)
{
    cJSON *request_id = NULL;
    cJSON *content = NULL;
    uint32_t biz_type = 10;
    cJSON *command = NULL;
    uint64_t money = 0;
    uint8_t broadcast_type = 0;
    const char *bank_bin = NULL;
    const char *prefix_sound = NULL;

    cJSON *root = NULL;

    ESP_LOGI(TAG, "mqtt_message_raw:%s",message);

    root = cJSON_Parse(message);
    if (!root) {
        ESP_LOGE(TAG, "Invalid format: [%s]", cJSON_GetErrorPtr());
        return false;
    }

    int json_item_num = cJSON_GetArraySize(root);
    ESP_LOGI(TAG, "broadcast_type JSON Items:%d", json_item_num);

    request_id = cJSON_GetObjectItem(root, "request_id");
    // Optional fields
    cJSON *bank_bin_js = cJSON_GetObjectItem(root, "bank_bin");
    if (bank_bin_js && cJSON_IsString(bank_bin_js) && bank_bin_js->valuestring && bank_bin_js->valuestring[0]) {
        bank_bin = bank_bin_js->valuestring;
    }
    cJSON *prefix_sound_js = cJSON_GetObjectItem(root, "prefix_sound");
    if (prefix_sound_js && cJSON_IsString(prefix_sound_js) && prefix_sound_js->valuestring && prefix_sound_js->valuestring[0]) {
        prefix_sound = prefix_sound_js->valuestring;
    }
    if(request_id == NULL){
        ESP_LOGW(TAG, "request_id format:ERR []");
        goto end;
    }
    if(!_get_biz_type_ret_code(message,&biz_type))
    {
        ESP_LOGW(TAG, "biz_type format:ERR []");
        goto end;
    }

    if(strstr(message, "command") == NULL)
    {
        if(!_get_broadcast_type_ret_code(message,&broadcast_type) || (strstr(message, "money") == NULL)){
            ESP_LOGW(TAG, "money format:ERR []");
            goto end;
        }
        ESP_LOGI(TAG, "request_id:%s biz_type:%ld broadcast_type:%d",request_id->valuestring,biz_type,broadcast_type);
        if(biz_type == 2 && (broadcast_type == 1))
        {
            // if(!AudMsgSend(MSG_AUDIO_BAND_MONEY,money,broadcast_type,request_id)){
            //     free(request_id);
            //     return false;
            // }
            mqtt_to_queue_raw_menoy(MSG_AUDIO_BAND_MONEY,money,broadcast_type,request_id->valuestring,
                                    bank_bin, prefix_sound);
        }
        else if(biz_type == 5 && (broadcast_type == 1))
        {
            int len = 0;
            if(_get_seccode_ret_code(message,&money,&len))
            {
            //     if(!AudMsgSend(MSG_AUDIO_SEC_CODE_MONEY,money,len,request_id)){
            //         free(request_id);
            //         return false;
            //     }
                mqtt_to_queue_raw_menoy(MSG_AUDIO_SEC_CODE_MONEY,money,len,request_id->valuestring,
                                        bank_bin, prefix_sound);
            }

        }
        else if(biz_type == 1)
        {
            if(_get_money_ret_code(message,&money))
            {
                if(broadcast_type == 1)
                {
                    // if(!AudMsgSend(MSG_AUDIO_AD_NO_MONEY,money,broadcast_type,request_id)){
                    //     free(request_id);
                    //     return false;
                    // }
                    mqtt_to_queue_raw_menoy(MSG_AUDIO_AD_NO_MONEY,money,broadcast_type,request_id->valuestring,
                                            bank_bin, prefix_sound);
                    // ESP_LOGI(TAG, "request_id:%s biz_type:%d broadcast_type:%d money:%lld",request_id->valuestring,biz_type,broadcast_type,money);
                }
                else if(broadcast_type == 2)
                {
                    // if(!AudMsgSend(MSG_AUDIO_AD_FIRST_MONEY,money,broadcast_type,request_id)){
                    //     free(request_id);
                    //     return false;
                    // }
                    mqtt_to_queue_raw_menoy(MSG_AUDIO_AD_FIRST_MONEY,money,broadcast_type,request_id->valuestring,
                                            bank_bin, prefix_sound);
                    // ESP_LOGI(TAG, "request_id:%s biz_type:%d broadcast_type:%d money:%lld",request_id->valuestring,biz_type,broadcast_type,money);
                }
                else if(broadcast_type == 3)
                {
                    // if(!AudMsgSend(MSG_AUDIO_AD_END_MONEY,money,broadcast_type,request_id)){
                    //     free(request_id);
                    //     return false;
                    // }
                    mqtt_to_queue_raw_menoy(MSG_AUDIO_AD_END_MONEY,money,broadcast_type,request_id->valuestring,
                                            bank_bin, prefix_sound);
                    // ESP_LOGI(TAG, "request_id:%s biz_type:%d broadcast_type:%d money:%lld",request_id->valuestring,biz_type,broadcast_type,money);
                }
            }
        }
    }
    else
    {
        if(biz_type == 3)
        {
            command = cJSON_GetObjectItem(root, "command");
            if(command == NULL){
                // ESP_LOGW(TAG, "command is not found in message %s", command);
                goto end;
            }
            //Paytm_TRACE("command:%s",command);
            if(!strcmp(command->valuestring,"get_device_info"))
            {
                // if(!AudMsgSend(MSG_AUDIO_CMD_DEVICE,0,broadcast_type,request_id)){
                //     free(request_id);
                //     return false;
                // }
                mqtt_to_queue_raw_menoy(MSG_AUDIO_CMD_DEVICE,0,broadcast_type,request_id->valuestring, NULL, NULL);
            }
            else if(!strcmp(command->valuestring,"check_update"))
            {
                // if(!AudMsgSend(MSG_AUDIO_CMD_UPDATE,0,broadcast_type,request_id)){
                //     free(request_id);
                //     return false;
                // }
                mqtt_to_queue_raw_menoy(MSG_AUDIO_CMD_UPDATE,0,broadcast_type,request_id->valuestring, NULL, NULL);
            }
            else if(!strcmp(command->valuestring,"reboot_device"))
            {
                // if(!AudMsgSend(MSG_AUDIO_CMD_REBOOT,0,broadcast_type,request_id)){
                //     free(request_id);
                //     return false;
                // }
                mqtt_to_queue_raw_menoy(MSG_AUDIO_CMD_REBOOT,0,broadcast_type,request_id->valuestring, NULL, NULL);
            }
            else if(!strcmp(command->valuestring,"push_audio"))
            {
                content =  cJSON_GetObjectItem(root, "command");
                if(content == NULL){
                    // ESP_LOGW(TAG, "request_id is not found in message %s", request_id);
                    goto end;
                }
                // if(!AudMsgCMDSend(MSG_AUDIO_CMD_PUSHAD,content,request_id)){
                //     goto end;
                // }
                mqtt_to_queue_raw_menoy(MSG_AUDIO_CMD_PUSHAD,0,broadcast_type,request_id->valuestring, NULL, NULL);
            }
            else if(!strcmp(command->valuestring,"ad_voice") || !strcmp(command->valuestring,"noti_voice")
                || !strcmp(command->valuestring,"push_welcome") || !strcmp(command->valuestring,"push_off")
                || !strcmp(command->valuestring,"play_sound"))
            {
                content = cJSON_GetObjectItem(root, "content");
                if (content == NULL) {
                    goto end;
                }
                cJSON *mode_js = cJSON_GetObjectItem(root, "mode");
                int mode = 1;
                if (mode_js) {
                    if (cJSON_IsNumber(mode_js)) mode = mode_js->valueint;
                    else if (cJSON_IsString(mode_js)) mode = atoi(mode_js->valuestring);
                }
                cJSON *priority_js = cJSON_GetObjectItem(root, "priority");
                int priority = 1;
                if (priority_js) {
                    if (cJSON_IsNumber(priority_js)) priority = priority_js->valueint;
                    else if (cJSON_IsString(priority_js)) priority = atoi(priority_js->valuestring);
                }
                soundbox_handle_cmd_message(content, request_id->valuestring, command->valuestring, mode , priority);
            }
        }

    }

end:
    cJSON_Delete(root);

    return true;
}


static int prvMountParse(int amount, char *buf, bool first){
    char tpath[32] = {0};
    int temp = 0;
    int hnum=0,num = 0;
    bool lam = false;
    bool and = false;
    char* values[] = {TTS_ID_MONEY_10, TTS_ID_MONEY_1, TTS_ID_MONEY_2, TTS_ID_MONEY_3, TTS_ID_MONEY_4, TTS_ID_MONEY_5, TTS_ID_MONEY_6, \
                            TTS_ID_MONEY_7, TTS_ID_MONEY_8, TTS_ID_MONEY_9};

    hnum = (amount%1000)/100;
    if(hnum > 0)
    {
        sprintf(tpath, "%dhun.mp3,", hnum);
        strcat(buf, tpath);
        lam = true;
    }
    else
    {
        if(first != true)
        {
            sprintf(tpath, "%dhun.mp3,", 0);
            strcat(buf, tpath);
            lam = true;
        }
    }

    temp = amount%10;
    // RTI_LOG("temp = %d",temp);

    num = (amount%100)/10;
    // RTI_LOG("num = %d",num);
    if(num > 0)
    {

        if((temp == 0 || temp == 1 || temp == 5))
        {
            sprintf(tpath, "num%d.mp3,", amount%100);
            strcat(buf, tpath);

            return 0;
        }

        if(num == 1){
            sprintf(tpath, "num%d.mp3,", amount%100);
            strcat(buf, tpath);

            return 0;
        }else{
            sprintf(tpath, "num%d0.mp3,", num);
            strcat(buf, tpath);
        }
    }
    else
    {
        if(lam == true)
        {
            and = true;
        }
    }

    if(temp > 0)
    {
        if(and == true)
        {
            sprintf(tpath, "num0%d.mp3,", temp);
            strcat(buf, tpath);

            return 0;
        }

        if(((temp == 4) && (num == 4)) || ((lam == false) && (temp == 4) && (num == 0)))
        {
            sprintf(tpath, "num%d.mp3,", temp);
            strcat(buf, tpath);
        }
        else
        {
            strcat(buf, values[temp]);
            strcat(buf, ",");
        }
    }

    return 0;
}

char *prvGetMoneyTTS(uint64_t vale , char *fliename){
    char buf[256] = {0};
    uint64_t temp = 0;
    uint64_t money = vale;
    // bool mot = false;
    int zero = false;
    unsigned long long divisors[5] = {1000000000, 1000000, 1000, 100 ,10};

    strcpy(buf, TTS_ID_MONEY_RECE);
    strcat(buf, ",");

    // ESP_LOGW(TAG,"money:%lld",money);
    {
        zero = true;

        if(money >= 1000000000000)
        {
            temp = money/1000000000000;
            prvMountParse(temp, buf, zero);
            strcat(buf, TTS_ID_MONEY_TRILLION);
            strcat(buf, ",");
            zero = false;
            money = money%1000000000000;
        }

        if(money >= divisors[0])
        {
            temp = money/divisors[0];
            prvMountParse(temp, buf, zero);
            strcat(buf, TTS_ID_MONEY_BILLION);
            strcat(buf, ",");
            zero = false;
            money = money%divisors[0];
        }

        if(money >= divisors[1])
        {
            temp = money/divisors[1];
            prvMountParse(temp, buf, zero);
            strcat(buf, TTS_ID_MONEY_MILLION);
            strcat(buf, ",");
            zero = false;
            money = money%divisors[1];
        }

        if(money >= divisors[2])
        {
            temp = money/divisors[2];
            prvMountParse(temp, buf, zero);
            strcat(buf, TTS_ID_MONEY_THOUSAND_2);
            strcat(buf, ",");
            zero = false;
            money = money%divisors[2];
        }

        if(money > 0)
        {
            prvMountParse(money, buf, zero);
            zero = false;
        }
    }

    strcat(buf, TTS_ID_MONEY_DONG);

    //ESP_LOGW(TAG,"money:%s",buf);
    memcpy(fliename, buf, strlen(buf));

    return TTS_ID_MONEY_1;

}

char *prvGetSECCODETTS(uint64_t vale , char *fliename, int len){
    char buf[256] = {0};
    uint64_t temp = 0;

    char* values[] = {TTS_ID_MONEY_0, TTS_ID_MONEY_1, TTS_ID_MONEY_2, TTS_ID_MONEY_3, "num4.mp3", TTS_ID_MONEY_5, TTS_ID_MONEY_6, \
                            TTS_ID_MONEY_7, TTS_ID_MONEY_8, TTS_ID_MONEY_9};


    strcpy(buf, TTS_ID_SECTBOOT_CODE);
    strcat(buf, ",");
    if(len == 4)
    {
        strcat(buf, values[vale/1000]);
        strcat(buf, ",");
        strcat(buf, "0.mp3");
        strcat(buf, ",");
        temp = vale%1000;
        strcat(buf, values[temp/100]);
        strcat(buf, ",");
        strcat(buf, "0.mp3");
        strcat(buf, ",");
        temp = temp%100;
        strcat(buf, values[temp/10]);
        strcat(buf, ",");
        strcat(buf, "0.mp3");
        strcat(buf, ",");
        temp = temp%10;
        strcat(buf, values[temp]);
        strcat(buf, ",");
        strcat(buf, "0.mp3");
    }
    else if(len == 5)
    {
        strcat(buf, values[vale/10000]);
        strcat(buf, ",");
        strcat(buf, "0.mp3");
        strcat(buf, ",");
        temp = vale%10000;
        strcat(buf, values[temp/1000]);
        strcat(buf, ",");
        strcat(buf, "0.mp3");
        strcat(buf, ",");
        temp = vale%1000;
        strcat(buf, values[temp/100]);
        strcat(buf, ",");
        strcat(buf, "0.mp3");
        strcat(buf, ",");
        temp = temp%100;
        strcat(buf, values[temp/10]);
        strcat(buf, ",");
        strcat(buf, "0.mp3");
        strcat(buf, ",");
        temp = temp%10;
        strcat(buf, values[temp]);
        strcat(buf, ",");
        strcat(buf, "0.mp3");
    }
    else if(len == 6)
    {
        strcat(buf, values[vale/100000]);
        strcat(buf, ",");
        strcat(buf, "0.mp3");
        strcat(buf, ",");
        temp = vale%100000;
        strcat(buf, values[temp/10000]);
        strcat(buf, ",");
        strcat(buf, "0.mp3");
        strcat(buf, ",");
        temp = vale%10000;
        strcat(buf, values[temp/1000]);
        strcat(buf, ",");
        strcat(buf, "0.mp3");
        strcat(buf, ",");
        temp = vale%1000;
        strcat(buf, values[temp/100]);
        strcat(buf, ",");
        strcat(buf, "0.mp3");
        strcat(buf, ",");
        temp = temp%100;
        strcat(buf, values[temp/10]);
        strcat(buf, ",");
        strcat(buf, "0.mp3");
        strcat(buf, ",");
        temp = temp%10;
        strcat(buf, values[temp]);
        strcat(buf, ",");
        strcat(buf, "0.mp3");
    }

    memcpy(fliename, buf, strlen(buf));

    return TTS_ID_MONEY_10;
}


char *prvGetVoltageTTS(uint8_t voltagePercent){
    if(voltagePercent > 100)
        return TTS_ID_BATTERY_100;
    char* voltagePerListCharger[] = {TTS_ID_BATTERY_LOW, TTS_ID_BATTERY_10, TTS_ID_BATTERY_20, TTS_ID_BATTERY_30, TTS_ID_BATTERY_40, TTS_ID_BATTERY_50, \
        TTS_ID_BATTERY_60, TTS_ID_BATTERY_70, TTS_ID_BATTERY_80, TTS_ID_BATTERY_90, TTS_ID_BATTERY_100};
    char* voltagePerList[] = {TTS_ID_BATTERY_LOW, TTS_ID_BATTERY_LOW, TTS_ID_BATTERY_20, TTS_ID_BATTERY_30, TTS_ID_BATTERY_40, TTS_ID_BATTERY_50, \
                            TTS_ID_BATTERY_60, TTS_ID_BATTERY_70, TTS_ID_BATTERY_80, TTS_ID_BATTERY_90, TTS_ID_BATTERY_100};

    if(battery_is_charging())
        return voltagePerListCharger[voltagePercent/10];
    else
        return voltagePerList[voltagePercent/10];
}

char* prvGetRssiTTS(int rssi){


    if(rssi < (-133) || rssi == (-111)){
        return TTS_ID_WIFI_STATUS_POOR;
    }else if(rssi >= (-93) && rssi < (-63)){
        return TTS_ID_WIFI_STATUS_SOSO;
    }else if(rssi >= (-63) && rssi < (-51)){
        return TTS_ID_WIFI_STATUS_GOOD;
    }else if(rssi >= (-51)){
        return TTS_ID_WIFI_STATUS_GOOD;
    }

    return TTS_ID_NETWORK_STATUS_POOR;
}

/**
 * @brief 计算字符串的MD5值
 *
 * @param input_string 输入字符串
 * @param output 输出缓冲区（至少33字节）
 */
void compute_md5(const char *input_string, char *output) {
    if (!input_string || !output) {
        ESP_LOGE(TAG, "Invalid input for MD5 computation");
        return;
    }

    mbedtls_md5_context ctx;
    unsigned char md5_hash[16];  // MD5哈希值（16字节）

    // 初始化MD5上下文
    mbedtls_md5_init(&ctx);

    // 开始MD5计算
    mbedtls_md5_starts(&ctx);

    // 更新内容（处理空字符串情况）
    size_t len = strlen(input_string);
    if (len > 0) {
        mbedtls_md5_update(&ctx, (const unsigned char *)input_string, len);
    }

    // 完成计算，获取哈希值
    mbedtls_md5_finish(&ctx, md5_hash);

    // 清理上下文
    mbedtls_md5_free(&ctx);

    // 将二进制哈希转换为十六进制字符串
    for (int i = 0; i < 16; i++) {
        sprintf(output + i * 2, "%02x", md5_hash[i]);
    }
    output[32] = '\0';  // 确保以null结尾
}

/**
 * @brief 计算文件内容的MD5值
 *
 * @param file_path SPIFFS中的文件路径
 * @param output 输出缓冲区（至少33字节）
 * @return esp_err_t
 */
esp_err_t compute_file_md5(const char *file_path, char *output) {
    if (!file_path || !output) {
        return ESP_ERR_INVALID_ARG;
    }

    FILE *file = fopen(file_path, "rb");
    if (!file) {
        ESP_LOGE(TAG, "Failed to open file: %s", file_path);
        return ESP_FAIL;
    }

    mbedtls_md5_context ctx;
    unsigned char md5_hash[16];
    unsigned char buffer[256];
    size_t bytes_read;

    mbedtls_md5_init(&ctx);
    mbedtls_md5_starts(&ctx);

    while ((bytes_read = fread(buffer, 1, sizeof(buffer), file)) > 0) {
        mbedtls_md5_update(&ctx, buffer, bytes_read);
    }

    mbedtls_md5_finish(&ctx, md5_hash);
    mbedtls_md5_free(&ctx);
    fclose(file);

    for (int i = 0; i < 16; i++) {
        sprintf(output + i * 2, "%02x", md5_hash[i]);
    }
    output[32] = '\0';

    return ESP_OK;
}


int _report_result(char *re_request_id, char *device_id, uint64_t timestamp, bool state)
{
    char *m_play_resp = malloc(256);
    if(m_play_resp == NULL){
        return -1;
    }

    if(state)
    {
        snprintf(m_play_resp, 256,
                "{\"re_request_id\":\"%s\", \"device_id\":\"%s\", \"timestamp\": \"%lld\",\"state\": \"success\"}", re_request_id, device_id,
                timestamp);
    }
    else
    {
        snprintf(m_play_resp, 256,
                "{\"re_request_id\":\"%s\", \"device_id\":\"%s\", \"timestamp\": \"%lld\",\"state\": \"fail\"}", re_request_id, device_id,
                timestamp);
    }

    mqtt_ctrl_publish(m_play_resp); // publish qua my_mqtt (topic_pub)

    if(m_play_resp){
        free(m_play_resp);
        m_play_resp = NULL;
    }

    return 0;
}


int _report_result_device_info(char *re_request_id, char *device_id)
{
    char lib_version[32] = {0};
    uint8_t mac[6] = {0};
    char mac_str[18+1] = {0};
    char *m_play_resp = malloc(1024);
    if(m_play_resp == NULL){
        return -1;
    }

    get_app_softerware_version(lib_version);
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(mac_str, sizeof(mac_str), MACSTR, MAC2STR(mac));

    uint64_t timestamp = (uint64_t)time(NULL); //ext_get_system_time();
    {

    wifi_ap_record_t ap_info;
    esp_wifi_sta_get_ap_info(&ap_info);

    esp_netif_ip_info_t ip_d;
    char ip_str[16] = {0};
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_get_ip_info(netif, &ip_d);
    snprintf(ip_str, sizeof(ip_str), IPSTR, IP2STR(&ip_d.ip));

        if(NULL == re_request_id)
        {
            snprintf(m_play_resp, 1024,
                    "{\"device_id\":\"%s\", \"timestamp\": \"%lld\",\"work_mode\": \"Wi-Fi\", \"battery_level\": \"%d\", \"iccid\": \"\", \"rssi\": \"%d\", \"ip\": \"%s\", \"mcc\": \"\", \"mnc\": \"\", \"lac\": \"\", \"cell\": \"\", \"mac_list\": \"%s\", \"soft_version\": \"%s\"}",
                        device_id,timestamp,battery_get_percent_reported(),ap_info.rssi,ip_str,mac_str,lib_version
                    );
        }
        else
        {
            snprintf(m_play_resp, 1024,
                    "{\"re_request_id\":\"%s\", \"device_id\":\"%s\", \"timestamp\": \"%lld\",\"work_mode\": \"Wi-Fi\", \"battery_level\": \"%d\", \"iccid\": \"\", \"rssi\": \"%d\", \"ip\": \"%s\", \"mcc\": \"\", \"mnc\": \"\", \"lac\": \"\", \"cell\": \"\", \"mac_list\": \"%s\", \"soft_version\": \"%s\"}",
                        re_request_id, device_id,timestamp,battery_get_percent_reported(),ap_info.rssi,ip_str,mac_str,lib_version
                    );
        }
    }

    mqtt_ctrl_publish(m_play_resp); // publish qua my_mqtt (topic_pub)
    free(m_play_resp);
    m_play_resp = NULL;

    return 0;
}

int unzip_folder(const char *zipFilePath, const char *outputDir)
{
    unzFile zipFile = unzOpen(zipFilePath);
    if (zipFile == NULL) {
        ESP_LOGW(TAG,"Cannot open zip file %s\n", zipFilePath);
        return -1;
    }
    ESP_LOGW(TAG,"succ open zip file %s\n", zipFilePath);


    if (unzGoToFirstFile(zipFile) != UNZ_OK) {
        ESP_LOGW(TAG,"Cannot go to first file in zip\n");
        unzClose(zipFile);
        return -2;
    }
    ESP_LOGI(TAG,"succ go to first file in zip\n");

    char fullFilePath[70];
    char filename[64];
    unz_file_info fileInfo;
    int ret = 0;

    char *buffer = malloc(1024);
    if (buffer == NULL) {
        ESP_LOGE(TAG, "Cannot allocate memory for buffer\n");
        unzClose(zipFile);
        return -6;
    }

    do {
        memset(filename,0,strlen(filename));
        // 获取文件信息
        if (unzGetCurrentFileInfo(zipFile, &fileInfo, filename, sizeof(filename), NULL, 0, NULL, 0) != UNZ_OK) {
            ESP_LOGW(TAG,"Cannot read file info\n");
            ret = -3;
            break;
        }
        // ESP_LOGW(TAG,"succ read file info filename1 = %s\n", filename);

        // 打开当前文件
        if (unzOpenCurrentFile(zipFile) != UNZ_OK) {
            ESP_LOGW(TAG,"Cannot open current file\n");
            ret = -4;
            break;
        }

        // ESP_LOGW(TAG,"succ open current file\n");

        if(filename[strlen(filename) - 1] == '/')
        {
            snprintf(fullFilePath, sizeof(fullFilePath), "%s/%s", outputDir, filename);
            ESP_LOGW(TAG,"mkdir create output file %s\n", fullFilePath);
            mkdir(fullFilePath, 0);
        }
        else
        {
            // 创建输出文件路径
            mkdir(outputDir, 0);
            snprintf(fullFilePath, sizeof(fullFilePath), "%s/%s", outputDir, filename);

            // 创建输出文件
            FILE *outFile = fopen(fullFilePath, "wb+");
            if (outFile == NULL) {
                ESP_LOGW(TAG,"Cannot create output file %s\n", fullFilePath);
                unzCloseCurrentFile(zipFile);
                ret = -5;
                break;
            }
            ESP_LOGI(TAG,"succ create output file %s\n", fullFilePath);
            // 读取文件内容并写入输出文件

            memset(buffer, 0, 1024);
            int bytesRead;
            while ((bytesRead = unzReadCurrentFile(zipFile, buffer, 1024)) > 0) {
                fwrite(buffer, 1, bytesRead, outFile);
            }

            // 关闭输出文件
            fclose(outFile);
        }

        // 关闭当前文件
        unzCloseCurrentFile(zipFile);
    } while (unzGoToNextFile(zipFile) != UNZ_END_OF_LIST_OF_FILE);

    if(buffer){
        free(buffer);
        buffer = NULL;
    }
    // 关闭 ZIP 文件
    unzClose(zipFile);

    ESP_LOGW(TAG,"unzip_folder succ !!!!!!!!!!!!!!!!!!!!!!!\n");

    return ret;
}

/**
 * @brief 打印指定目录及其子目录中的所有文件
 *
 * @param base_path SPIFFS 挂载的基础路径 (如 "/spiffs")
 * @param indent 缩进字符串 (用于递归显示目录层级)
 */
static void print_directory_recursive(const char *base_path, const char *indent)
{
    DIR *dir = opendir(base_path);
    if (!dir) {
        ESP_LOGE(TAG, "Failed to open directory: %s", base_path);
        return;
    }

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        // 跳过当前目录和上级目录
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        // 构建完整路径
        char full_path[300];
        snprintf(full_path, sizeof(full_path), "%s/%s", base_path, entry->d_name);

        // 获取文件/目录信息
        struct stat stat_buf;
        if (stat(full_path, &stat_buf) != 0) {
            ESP_LOGW(TAG, "Failed to stat: %s", full_path);
            continue;
        }

        if (S_ISDIR(stat_buf.st_mode)) {
            // 处理目录
            ESP_LOGW(TAG, "%s %s/", indent, entry->d_name);

            // 准备下一级缩进
            char new_indent[32];
            snprintf(new_indent, sizeof(new_indent), "%s  ", indent);

            // 递归处理子目录
            print_directory_recursive(full_path, new_indent);
        } else {
            // 处理文件
            const char *size_unit = "B";
            double size = stat_buf.st_size;

            // 自动转换文件大小单位
            if (size > 1024 * 1024) {
                size /= (1024 * 1024);
                size_unit = "MB";
            } else if (size > 1024) {
                size /= 1024;
                size_unit = "KB";
            }

            ESP_LOGW(TAG, "%s %s (%.2f %s)", indent, entry->d_name, size, size_unit);
        }
    }

    closedir(dir);
}

/**
 * @brief 打印 SPIFFS 整个文件系统目录结构
 *
 * @param base_path SPIFFS 挂载的基础路径 (如 "/spiffs")
 */
void print_spiffs_directory(const char *base_path)
{
    ESP_LOGW(TAG, "SPIFFS File System Directory:");
    ESP_LOGW(TAG, "┌───────────────────────────────────");

    // 获取 SPIFFS 分区信息
    size_t total = 0, used = 0;
    esp_err_t ret = esp_spiffs_info(NULL, &total, &used);

    if (ret == ESP_OK) {
        ESP_LOGW(TAG, "| Partition: %s", base_path);
        ESP_LOGW(TAG, "| Total Size: %d KB", (int)(total / 1024));
        ESP_LOGW(TAG, "| Used Space: %d KB", (int)(used / 1024));
        ESP_LOGW(TAG, "| Free Space: %d KB", (int)((total - used) / 1024));
        ESP_LOGW(TAG, "└───────────────────────────────────");
    } else {
        ESP_LOGW(TAG, "│ Failed to get SPIFFS info");
        ESP_LOGW(TAG, "└───────────────────────────────────");
    }

    // 开始递归打印目录
    print_directory_recursive(base_path, "│ ");

    ESP_LOGW(TAG, "└───────────────────────────────────");
}


int unzip_audioflie(const char *zip_file_path)
{
    const char *file_path = zip_file_path;
    int ret = 0;
    const char *out_file_path = "/spiffs/resource";

    ret = unzip_folder(file_path, out_file_path);
    ESP_LOGW(TAG,"Folder upzipped successfully![%d]\n",ret);
    print_spiffs_directory("/spiffs");

    return ret;
}

esp_err_t soundbox_read_resource_version(char *version, size_t len)
{
    if (version == NULL || len == 0) {
        ESP_LOGE(TAG, "Invalid parameters for reading resource version");
        return ESP_ERR_INVALID_ARG;
    }

    FILE *file = fopen("/spiffs/resource/resource_list.json", "r");
    if (!file) {
        ESP_LOGE(TAG, "Failed to open resource_list.json for reading");
        return ESP_FAIL;
    }

    // 获取文件大小
    fseek(file, 0, SEEK_END);
    long file_size = ftell(file);
    fseek(file, 0, SEEK_SET);

    if (file_size <= 0) {
        ESP_LOGE(TAG, "Invalid file size: %ld", file_size);
        fclose(file);
        return ESP_FAIL;
    }

    // 分配内存读取文件内容
    char *file_content = malloc(file_size + 1);
    if (!file_content) {
        ESP_LOGE(TAG, "Failed to allocate memory for file content");
        fclose(file);
        return ESP_ERR_NO_MEM;
    }

    size_t read_bytes = fread(file_content, 1, file_size, file);
    fclose(file);

    if (read_bytes != file_size) {
        ESP_LOGE(TAG, "Failed to read complete file");
        free(file_content);
        return ESP_FAIL;
    }

    file_content[file_size] = '\0';

    // 解析JSON
    cJSON *json = cJSON_Parse(file_content);
    if (!json) {
        ESP_LOGE(TAG, "Failed to parse JSON");
        free(file_content);
        return ESP_FAIL;
    }

    cJSON *version_item = cJSON_GetObjectItem(json, "version");
    if (!version_item || !cJSON_IsString(version_item)) {
        ESP_LOGE(TAG, "Failed to get version from JSON");
        cJSON_Delete(json);
        free(file_content);
        return ESP_FAIL;
    }

    strncpy(version, version_item->valuestring, len - 1);
    version[len - 1] = '\0';

    cJSON_Delete(json);
    free(file_content);

    ESP_LOGI(TAG, "Resource version read successfully: %s", version);
    return ESP_OK;
}

esp_err_t soundbox_save_resource_version(const char *version)
{
    if (version == NULL) {
        ESP_LOGE(TAG, "Invalid parameters for saving resource version");
        return ESP_ERR_INVALID_ARG;
    }

    // 创建新的JSON对象
    cJSON *json = cJSON_CreateObject();
    if (!json) {
        ESP_LOGE(TAG, "Failed to create JSON object");
        return ESP_FAIL;
    }

    // 添加字段
    cJSON_AddStringToObject(json, "resource_name", "audio_file");
    cJSON_AddStringToObject(json, "version", version);
    cJSON_AddStringToObject(json, "resource_type", "FILE");

    // 将JSON对象转换为字符串
    char *json_string = cJSON_PrintUnformatted(json);
    if (!json_string) {
        ESP_LOGE(TAG, "Failed to print JSON to string");
        cJSON_Delete(json);
        return ESP_FAIL;
    }

    // 写入文件
    FILE *file = fopen("/spiffs/resource/resource_list.json", "w");
    if (!file) {
        ESP_LOGE(TAG, "Failed to open resource_list.json for writing");
        cJSON_Delete(json);
        free(json_string);
        return ESP_FAIL;
    }

    fprintf(file, "%s", json_string);
    fclose(file);

    cJSON_Delete(json);
    free(json_string);

    ESP_LOGI(TAG, "Resource version saved successfully: %s", version);
    return ESP_OK;
}
