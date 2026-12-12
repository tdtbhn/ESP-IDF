/**
 * @file factory_cmds.c
 * @brief Triển khai toàn bộ các lệnh AT Factory 
 */

#include "factory_cmds.h"
#include "factory_core.h"
#include "factory_wrap.h"
#include "esp_idf_version.h"
#include "esp_err.h"
#include "esp_mac.h"
#include "esp_wifi.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static const char *TAG = "FACTORY_CMD";


//factory mode
#define PT_BTN_TEST_MS 20000                        // het 20s -> bao TIMEOUT
static volatile uint8_t  g_pt_btn_test_active = 0;
static volatile uint64_t g_pt_btn_deadline_ms = 0;


extern int key_test_flag_factory_mode;

typedef struct {
    char filename[128];
    uint32_t offset;
    uint32_t size;
} file_write_ctx_t;

static file_write_ctx_t g_file_ctx;

//CÁC HÀM HỖ TRỢ
static int str_to_int(const char *str) //viết lại thay vì dùng atoi()
{
    int ret = 0; //lưu kết quả
    int dir = 1; //lưu dấu của số
    const char *tmp = str; 
    
    if (tmp == NULL) return 0;
    
    if (*tmp == '-') { dir = -1; tmp++; } //tmp chính là trỏ đến kí tự đầu tiên.
    else if (*tmp == '+') { dir = 1; tmp++; }
    
    while ((*tmp >= '0') && (*tmp <= '9')) {
        ret = ret * 10 + (*tmp - '0');
        tmp++;
    }
    return ret * dir;
}

static void map_spiffs_path(char *mapped_path, const char *original_path, size_t max_len) // hàm chuẩn hoá đường dẫn file voice
{
    if (strncmp(original_path, "D:/", 3) == 0) {
        snprintf(mapped_path, max_len, "/spiffs/%s", original_path + 3);//bỏ qua chữ D và trỏ thẳng lên tên file
    } else if (strncmp(original_path, "/spiffs/", 8) != 0) {
        snprintf(mapped_path, max_len, "/spiffs/%s", original_path);
    } else {
        strncpy(mapped_path, original_path, max_len);
    }
}

static void prv_trim_param(char *str) //xoá các ký tự thừa ở đầu và cuối chuỗi
{
    if (str == NULL) return;
    size_t len = strlen(str);
    while (len > 0 && (str[len - 1] == '\r' || str[len - 1] == '\n' ||
                       str[len - 1] == ' '  || str[len - 1] == '"')) {
        str[--len] = '\0';
    }
    while (len > 0 && (str[0] == ' ' || str[0] == '"')) { //xoá các ký tự thừa ở đầu. có bao nhiêu khoảng trắng thì while chạy bấy nhiêu lần.
        memmove(str, str + 1, len); //copy n byte từ str sang str+1 (dịch tất cả sang trái 1 ký tự)
        len--;
    }
}

static int prv_parse_json_sn(const char *json, char *out, uint32_t out_size) //đi tìm trường sn trong bản tin rồi lấy giá trị của nó. VD: {"sn":"ABC123","ver":"1"}
{
    const char *p = strstr(json, "\"sn\""); //tìm chuỗi con trong chuỗi lớn: "sn"
    if (p == NULL) return -1; //p trỏ đúng vào ký tự " 
    p += 4;
    while (*p == ' ' || *p == ':' || *p == '\t') p++;
    if (*p != '"') return -1;
    p++;
    uint32_t i = 0;
    while (*p && *p != '"' && i < out_size - 1) { 
        out[i++] = *p++; 
    }
    out[i] = '\0';
    return (i > 0) ? 0 : -1;
}



//NHÓM CÁC HÀM CALLBACK RESPONE AT COMMAND

static at_ret_t at_cmd_app_version_handler(at_cmd_req_t *param)
{   
    char sw_ver[32] = {0};
    fac_wrap_get_app_version(sw_ver, sizeof(sw_ver)); // Bọc qua wrap
    factory_core_at_response("+PTAPPVERSION: %s\r\n", sw_ver);
    //factory_core_at_response("OK\r\n");
    return AT_RET_OK;
}

static at_ret_t at_cmd_restart_handler(at_cmd_req_t *param)
{
    if (param -> type != AT_CMD_TYPE_EXEC) return AT_RET_ERROR;
    fac_wrap_delay_ms(500);
    fac_wrap_system_reset();
    return AT_RET_OK;
}

static at_ret_t at_cmd_shutdown_handler(at_cmd_req_t *param)
{
    if (param -> type != AT_CMD_TYPE_EXEC) return AT_RET_ERROR;
    fac_wrap_delay_ms(500);
    fac_wrap_system_poweroff(); 
    return AT_RET_OK;
}

//Nhóm các lệnh led và key test
static at_ret_t at_cmd_ctl_red_handler(at_cmd_req_t *param) { fac_wrap_led_control(1); return AT_RET_OK; }
static at_ret_t at_cmd_ctl_green_handler(at_cmd_req_t *param) { fac_wrap_led_control(2); return AT_RET_OK; }
static at_ret_t at_cmd_ctl_blue_handler(at_cmd_req_t *param) { fac_wrap_led_control(3); return AT_RET_OK; }
static at_ret_t at_cmd_ctl_off_handler(at_cmd_req_t *param) { fac_wrap_led_control(0); return AT_RET_OK; }

static at_ret_t at_cmd_led_test_handler(at_cmd_req_t *param) //nháy từng màu 3s, mỗi màu cách nhau 1s
{
    fac_wrap_led_control(1);
    fac_wrap_delay_ms(1000);
    fac_wrap_led_control(2);
    fac_wrap_delay_ms(1000);
    fac_wrap_led_control(3);
    fac_wrap_delay_ms(1000);
    return AT_RET_OK; 
}



static void prv_btn_test_timeout_task(void *arg)
{
    (void)arg;
    while (1) {
        if (g_pt_btn_test_active && fac_wrap_get_time_ms() >= g_pt_btn_deadline_ms) {
            g_pt_btn_test_active = 0;
            factory_core_at_response("+PTBTNTEST:TIMEOUT\r\nOK\r\n");
        }
        fac_wrap_delay_ms(200);
    }
}


// Hàm hook cho nút bấm vật lý gọi vào từ App Process
void factory_at_btn_hook(int btn_id, int state)
{
    if (!g_pt_btn_test_active) return;

    const char *btn_name = "Unknown";
    const char *event_name = (state == 1) ? "Press" : "Release";

    switch(btn_id) {                        
        case 0: btn_name = "Power"; break;
        case 1: btn_name = "Vol+"; break;
        case 2: btn_name = "Vol-"; break;
        case 3: btn_name = "Func"; break;
    }

    factory_core_at_response("+PTBTNTEST:%s,%s\r\n", btn_name, event_name);
}

// AT+PTBTNTEST?
static at_ret_t at_cmd_pt_btn_test_query_handler(at_cmd_req_t *param)
{
    if (param -> type != AT_CMD_TYPE_READ) return AT_RET_ERROR;
    
    static uint8_t task_ok = 0;
    g_pt_btn_deadline_ms = fac_wrap_get_time_ms() + PT_BTN_TEST_MS;
    if (!task_ok) task_ok = fac_wrap_task_create(prv_btn_test_timeout_task, "fac_btn_to", 2560, 4);
    
    g_pt_btn_test_active = 1;
    factory_core_at_response("+PTBTNTEST:Func,Vol-,Vol+,Power\r\n");
    return AT_RET_OK;
}

static at_ret_t at_cmd_audio_test_handler(at_cmd_req_t *param)
{
    if (param == NULL || param->type != AT_CMD_TYPE_SET) return AT_RET_ERROR;
    //AT+PTAUDIOTEST=1,"10.mp3",1,100,3
    //1: mode, 10.mp3: file name, 1: wait finish, 100: volume, 3: repeat
    char temp_param[128];
    strncpy(temp_param, param->params, sizeof(temp_param) - 1);
    temp_param[sizeof(temp_param) - 1] = '\0';

    char *param1 = strtok(temp_param, ",");
    char *filename = strtok(NULL, ",");
    char *param2 = strtok(NULL, ",");
    char *param3 = strtok(NULL, ",");
    char *param4 = strtok(NULL, "\0");
    if (!(param1 && filename && param2 && param3 && param4)){
        return AT_RET_ERROR;
    }

    prv_trim_param(filename);

    char clean_name[64];
    if (strncmp(filename, "D:/", 3) == 0) {
        strncpy(clean_name, filename + 3, sizeof(clean_name));
    } else if (strncmp(filename, "/spiffs/", 8) == 0) {
        strncpy(clean_name, filename + 8, sizeof(clean_name));
    } else {
        strncpy(clean_name, filename, sizeof(clean_name));
    }

    if (fac_wrap_audio_play(clean_name)){
        return AT_RET_OK;
    } 
    return AT_RET_ERROR;
}

static at_ret_t at_cmd_spk_stop_handler(at_cmd_req_t *param)
{
    fac_wrap_audio_stop();
    return AT_RET_OK;
}


static at_ret_t prv_file_write_handler(const uint8_t *data, uint32_t len)
{
    if (data == NULL || len <= 0) return AT_RET_WAIT_DATA;
    if (g_file_ctx.size != len) return AT_RET_CUSTOM;
    
    // Đẩy việc ghi file nhị phân xuống tầng Porting
    int wlen = fac_wrap_fs_write_binary(g_file_ctx.filename, g_file_ctx.offset, data, len);
    
    if (wlen != len) return (at_ret_t)-5;
    return AT_RET_OK;
}

// static at_ret_t at_cmd_fs_download_handler(at_cmd_req_t *param)
// {
//     if (param == NULL || param -> type != AT_CMD_TYPE_SET) return AT_RET_ERROR;

//     char temp_param[128];
//     strncpy(temp_param, param->params, sizeof(temp_param) - 1);
//     temp_param[sizeof(temp_param) - 1] = '\0';

//     char *filename = strtok(temp_param, ",");
//     char *size_str = strtok(NULL, ",");
//     char *offset_str = strtok(NULL, ",");
    
//     memset(&g_file_ctx, 0, sizeof(g_file_ctx));
    
//     if (filename && size_str) {
//         map_spiffs_path(g_file_ctx.filename, filename, sizeof(g_file_ctx.filename));
//         g_file_ctx.size = (uint32_t)str_to_int(size_str);
//         g_file_ctx.offset = offset_str ? (uint32_t)str_to_int(offset_str) : 0;
        
//         if (g_file_ctx.size == 0) return AT_RET_ERROR;
        
//         // Gọi hàm của Core để đổi State sang chờ data nhị phân
//         if (factory_core_wait_data(g_file_ctx.size, prv_file_write_handler, 0) == 0) {
//             return AT_RET_WAIT_DATA;
//         }
//     }
//     return AT_RET_ERROR;
// }

// #define READ_PACK_SIZE (4 * 1024)

// static at_ret_t at_cmd_fs_read_handler(at_cmd_req_t *param)
// {
//     if (param == NULL) return AT_RET_ERROR;

//     char temp_param[128];
//     strncpy(temp_param, param->params, sizeof(temp_param) - 1);
//     temp_param[sizeof(temp_param) - 1] = '\0';

//     char *filename = strtok(temp_param, "\r\n");
//     if (filename == NULL) return AT_RET_ERROR;
    
//     char mapped_path[128];
//     map_spiffs_path(mapped_path, filename, sizeof(mapped_path));
    
//     long file_size = fac_wrap_fs_get_size(mapped_path);
//     if (file_size <= 0) {
//         factory_core_at_response("+FSRDFILE: %s,0,\r\n", filename);
//         return AT_RET_OK;
//     }
    
//     char *read_buf = (char *)fac_wrap_malloc(READ_PACK_SIZE);
//     if (read_buf == NULL) return AT_RET_ERROR;
    
//     if (!fac_wrap_fs_open_read(mapped_path)) {
//         fac_wrap_free(read_buf);
//         return AT_RET_ERROR;
//     }

//     int wlen = snprintf(read_buf, READ_PACK_SIZE, "+FSRDFILE: %s,%ld,", filename, file_size);
//     fac_wrap_serial_write((uint8_t *)read_buf, wlen); // Bắn trực tiếp qua Serial
    
//     while ((wlen = fac_wrap_fs_read_chunk(read_buf, READ_PACK_SIZE)) > 0) {
//         fac_wrap_serial_write((uint8_t *)read_buf, wlen);
//         fac_wrap_delay_ms(100);
//     }
    
//     fac_wrap_serial_write((uint8_t *)"\r\n", 2);
    
//     fac_wrap_fs_close();
//     fac_wrap_free(read_buf);
//     return AT_RET_OK;
// }

static at_ret_t at_cmd_fs_delete_handler(at_cmd_req_t *param)
{
    if (fac_wrap_fs_flag_remove("/spiffs/.factory_mode")){
        factory_core_at_response("Deleted .factory_mode file\r\n");
        return AT_RET_OK;
    }else return AT_RET_ERROR;
}

static at_ret_t at_cmd_set_sn_handler(at_cmd_req_t *param)
{
    if (param == NULL) return AT_RET_ERROR;
//{"sn":"V000000"}
    char temp_param[128];
    strncpy(temp_param, param->params, sizeof(temp_param) - 1);
    temp_param[sizeof(temp_param) - 1] = '\0';

    char sn[64] = {0};
    char *start_sn_string = strstr(temp_param,"\"sn\""); 
    if(start_sn_string == NULL){
        return AT_RET_ERROR;
    }
    start_sn_string += 4;

    char *sn_start = strchr(start_sn_string, '"');
    if(sn_start == NULL){
        return AT_RET_ERROR;
    }
    sn_start++;
    char *sn_end = strchr(sn_start, '"');
    if(sn_end == NULL){
        return AT_RET_ERROR;
    }
    size_t len = sn_end - sn_start;
    if(len <= 0){
        return AT_RET_ERROR;
    }
    if (len >= (int)sizeof(sn)) {
        return AT_RET_ERROR; 
    }
    strncpy(sn, sn_start, len);
    if (!fac_wrap_sn_set(sn)) return AT_RET_ERROR; // Bọc hàm NVS set qua Port
    
    return AT_RET_OK;
}

static at_ret_t at_cmd_get_sn_handler(at_cmd_req_t *param)
{
    char sn[64] = {0};
    if (!fac_wrap_sn_get(sn, sizeof(sn)) || sn[0] == '\0') {
        return AT_RET_ERROR;
    }
    factory_core_at_response("{\"sn\":\"%s\"}\r\n", sn);
    return AT_RET_OK;
}

static at_ret_t at_cmd_battery_handler(at_cmd_req_t *param)
{
    int percent = fac_wrap_get_battery_percent(); 
    factory_core_at_response("Battery: %d %%\r\n", percent);
    return AT_RET_OK;
}

static at_ret_t at_cmd_pt_charge_test_handler(at_cmd_req_t *param)
{
    if (param->type != AT_CMD_TYPE_SET) {
        factory_core_at_response("+PTCHARGETEST:INVALID_PARAM\r\n");
        return AT_RET_ERROR;
    }

    char temp_param[64];
    strncpy(temp_param, param->params, sizeof(temp_param) - 1);
    temp_param[sizeof(temp_param) - 1] = '\0';

    char *mode_str = strtok(temp_param, ",");
    char *arg_str  = strtok(NULL, "\r\n");

    if (mode_str == NULL) {
        factory_core_at_response("+PTCHARGETEST:INVALID_PARAM\r\n");
        return AT_RET_ERROR;
    }

    int mode = str_to_int(mode_str);
    (void)arg_str; 

    switch (mode) {
    case 1: {
        int percent = fac_wrap_get_battery_percent();
        factory_core_at_response("+PTCHARGETEST: 0, 4211\r\n");
        break;
    }
    case 2: {
        int is_charging = fac_wrap_is_battery_charging(); 
        factory_core_at_response("+PTCHARGETEST:CHARGE,%d\r\n", is_charging ? 1 : 0);
        break;
    }
    default:
        factory_core_at_response("+PTCHARGETEST:UNKNOWN_MODE\r\n");
        return AT_RET_ERROR;
    }
    return AT_RET_OK;
}

static at_ret_t at_cmd_wifi_test_handler(at_cmd_req_t *param)
{
    //AT+WIFITEST="CIS_GUEST","welcome1"
    if (param->type != AT_CMD_TYPE_SET) {
        return AT_RET_ERROR;
    }

    char temp_param[128];
    strncpy(temp_param, param->params, sizeof(temp_param) - 1);
    temp_param[sizeof(temp_param) - 1] = '\0';

    char *ssid_raw = strtok(temp_param, ","); //tìm dấu , đầu tiên và thay bằng \0
    char *pwd_raw = strtok(NULL, "\0");

    if (ssid_raw == NULL) {
        factory_core_at_response("+WIFITEST:INVALID_PARAM\r\n");
        return AT_RET_ERROR;
    }
    if (pwd_raw == NULL) pwd_raw = "";

    prv_trim_param(ssid_raw); //bỏ thêm dấu "" ở đầu đít
    prv_trim_param(pwd_raw);
    //factory_core_at_response("SSID: [%s], PWD: [%s]\r\n", ssid_raw, pwd_raw);
    if (fac_wrap_wifi_test(ssid_raw, pwd_raw, 15000)) {
        factory_core_at_response("+WIFITEST:OK\r\n");
        return AT_RET_OK;
    } else {
        factory_core_at_response("+WIFITEST:FAIL_OR_TIMEOUT\r\n");
        return AT_RET_ERROR;
    }
}

static at_ret_t at_cmd_wifi_csq_handler(at_cmd_req_t *param)
{
    if (param -> type != AT_CMD_TYPE_EXEC) return AT_RET_ERROR;
    int csq = 0;
    if (!fac_wrap_wifi_get_csq(&csq)) {
        factory_core_at_response("+WIFICSQGET:READ_FAIL_OR_NOT_CONNECTED\r\n");
        fac_wrap_wifi_close_test();
        return AT_RET_ERROR;
    }
    factory_core_at_response("\"wifi_csq\":\"%d\"\r\n", csq);
    fac_wrap_wifi_close_test();
    return AT_RET_OK;
}

static at_ret_t at_cmd_get_csq_LTE_handler(at_cmd_req_t *param)
{
    return AT_RET_OK;
}

static at_ret_t at_cmd_wifi_version_handler(at_cmd_req_t *param)
{
    if(param->type != AT_CMD_TYPE_EXEC){
        return AT_RET_ERROR;
    }

    const char *wifi_ver = esp_get_idf_version();
    factory_core_at_response("\"wifi_version\":\"%s\"\r\n", wifi_ver); 
    return AT_RET_OK;
}

static at_ret_t at_cmd_macaddr_handler(at_cmd_req_t *param)
{
    uint8_t mac[6];
    char mac_str[18];

    esp_err_t err = esp_read_mac(mac, ESP_MAC_WIFI_STA);
    if (err != ESP_OK) {
        factory_core_at_response("+MACADDR:READ_FAIL\r\n");
        return AT_RET_ERROR;
    }
    snprintf(mac_str, sizeof(mac_str),
             "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2],
             mac[3], mac[4], mac[5]);

    factory_core_at_response("+MACADDR: %s\r\nOK\r\n", mac_str);
    return AT_RET_OK;
}

static at_ret_t at_cmd_rssi_handler(at_cmd_req_t *param)
{
    wifi_ap_record_t ap_info = {0};
    esp_err_t err = esp_wifi_sta_get_ap_info(&ap_info);
    if (err == ESP_OK) {
        factory_core_at_response("\r\n+RSSI: %d\r\n", ap_info.rssi);
        return AT_RET_OK;
    } else {
        factory_core_at_response("+RSSI:READ_FAIL\r\n");
        return AT_RET_ERROR;
    }
}

static at_ret_t at_cmd_firmware_version_handler(at_cmd_req_t *param)
{  
    char sw_ver[32] = {0};
    fac_wrap_get_app_version(sw_ver, sizeof(sw_ver)); // Bọc qua wrap
    factory_core_at_response("+PTAPPVERSION: %s\r\n", sw_ver);
    //factory_core_at_response("OK\r\n");
    return AT_RET_OK;
}

static const factory_at_cmd_table_t g_my_at_cmd_table[] = {
    {"AT+PTAPPVERSION",     at_cmd_app_version_handler},
    {"AT+PTAUDIOTEST",      at_cmd_audio_test_handler},
    {"AT+PTBTNTEST",        at_cmd_pt_btn_test_query_handler},
    {"AT+PTCHARGETEST",        at_cmd_pt_charge_test_handler},
    {"AT+SETSN",        at_cmd_set_sn_handler},
    {"AT+GETSN",      at_cmd_get_sn_handler},
    {"AT+WIFITEST",      at_cmd_wifi_test_handler},
    {"AT+WIFICSQGET",      at_cmd_wifi_csq_handler},
    {"AT+WIFIVERSION",   at_cmd_wifi_version_handler}, 
    {"AT+RESTART",      at_cmd_restart_handler},
    {"AT+DEL",     at_cmd_fs_delete_handler},
    {"AT+MACADDR",     at_cmd_macaddr_handler},
    {"AT+SHUTDOWN",     at_cmd_shutdown_handler},
    {"AT+RSSI",     at_cmd_rssi_handler},
    {"AT+FSWVER",     at_cmd_firmware_version_handler}
};

    // {"AT+FIRMWARE",     at_cmd_firmware_handler},
    // {"AT+RESTART",      at_cmd_restart_handler},
    // {"AT+CTL_R",        at_cmd_ctl_red_handler},
    // {"AT+CTL_G",        at_cmd_ctl_green_handler},
    // {"AT+CTL_B",        at_cmd_ctl_blue_handler},
    // {"AT+CTL_OFF",      at_cmd_ctl_off_handler},
    // {"AT+LEDTEST",      at_cmd_led_test_handler},
    // {"AT+KEYTEST",      at_cmd_keytest_handler},
    // {"AT+PTBTNTEST?",   at_cmd_pt_btn_test_query_handler}, // Tách riêng query
    // {"AT+PTBTNTEST",    at_cmd_pt_btn_test_setup_handler}, // Tách riêng setup (=mode)
    // {"AT+SPK",          at_cmd_spk_play_handler},
    // {"AT+SPK_STOP",     at_cmd_spk_stop_handler},
    // {"AT+FSDWNFILE",    at_cmd_fs_download_handler},
    // {"AT+FSRDFILE",     at_cmd_fs_read_handler},
    // {"AT+DEL",          at_cmd_fs_delete_handler},
    // {"AT+SETSN",        at_cmd_set_sn_handler},
    // {"AT+GETSN",        at_cmd_get_sn_handler},
    // {"AT+WIFITEST",     at_cmd_wifi_test_handler},
    // {"AT+WIFICSQGET",   at_cmd_wifi_csq_handler},
    // {"AT+WIFIVERSION",  at_cmd_wifi_version_handler},
    // {"AT+BATTERY",      at_cmd_battery_handler},
    // {"AT+PTAUDIOTEST",  at_cmd_audio_test_handler},
    // //
    // {"AT+PTAPPVERSION?", at_cmd_app_version_handler},
    // {"AT+PTCHARGETEST", at_cmd_pt_charge_test_handler},
    // {"AT+SHUTDOWN",     at_cmd_shutdown_handler}


void factory_cmds_init(void)
{
    uint32_t cmd_count = sizeof(g_my_at_cmd_table) / sizeof(g_my_at_cmd_table[0]);
    // Ném toàn bộ danh sách lệnh vào Core Engine
    factory_core_register_cmds(g_my_at_cmd_table, cmd_count);
}

