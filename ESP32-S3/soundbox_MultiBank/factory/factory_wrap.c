/**
 * @file factory_wrap.c
 * @brief viết phần ruột cho các hàm bọc tương ứng với từng sdk
 * @note khi đổi sang SDK khác chỉ cần viết lại file này.
 */

#include "factory_wrap.h"
#include "factory_core.h"

// THƯ VIỆN ESP-IDF & FREERTOS CHUẨN
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/usb_serial_jtag.h" // Driver UART qua cổng Type-C của ESP32-S3
#include <sys/stat.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_event.h"
#include "esp_netif.h"

//CÁC THƯ VIỆN RIÊNG 
#include "board_def.h"
#include "led.h"
#include "power_ctrl.h"
#include "audio_player.h"
#include "audio_PlayMP3.h"
#include "dev_info.h"
#include "app_device.h"
//#include "wifi_tcp.h"
#include "battery_charger.h"


static const char *TAG = "FAC_WRAP";


//OS & task
bool fac_wrap_task_create(void (*task_func)(void*), const char* name, uint32_t stack_size, uint32_t priority)
{
    BaseType_t ret = xTaskCreate(task_func, name, stack_size, NULL, priority, NULL);
    return (ret == pdPASS);
}

void fac_wrap_delay_ms(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

uint64_t fac_wrap_get_time_ms(void)
{
    return esp_timer_get_time() / 1000;
}

void* fac_wrap_malloc(size_t size)
{
    return malloc(size); 
}

void fac_wrap_free(void *ptr)
{
    if (ptr) free(ptr);
}


//Giao tiếp serial (USB Type-C JTAG/SERIAL)

#define FACTORY_AT_RX_BUF_SIZE 1024

int fac_wrap_serial_init(void)
{
    usb_serial_jtag_driver_config_t usb_config = {
        .rx_buffer_size = FACTORY_AT_RX_BUF_SIZE,
        .tx_buffer_size = FACTORY_AT_RX_BUF_SIZE,
    };
    
    // Khởi tạo Driver. Sẽ trả về ESP_OK nếu chưa gọi, hoặc báo lỗi nếu Console đã chiếm.
    esp_err_t err = usb_serial_jtag_driver_install(&usb_config);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return -1;
    }
    return 0;
}

int fac_wrap_serial_read(uint8_t *buf, uint32_t max_len, uint32_t timeout_ms)
{
    // Đọc byte từ IC USB JTAG
    return usb_serial_jtag_read_bytes(buf, max_len, pdMS_TO_TICKS(timeout_ms));
}

void fac_wrap_serial_write(const uint8_t *buf, uint32_t len)
{
    // Ghi dữ liệu ra cáp Type-C
    usb_serial_jtag_write_bytes((const char *)buf, len, pdMS_TO_TICKS(100));
}

//Hệ thống và ngoại vi
void fac_wrap_system_reset(void) { esp_restart(); }
void fac_wrap_system_poweroff(void) { poweroff_fac(); }

bool fac_wrap_fs_flag_exists(const char *path)
{
    struct stat st = {0};//struct stat là một cấu trúc do thư viện <sys/stat.h> định nghĩa, dùng để lưu thông tin về file.
    return (stat(path, &st) == 0);
}

bool fac_wrap_fs_flag_remove(const char *path)
{
    if (remove(path) == 0){
        return true;
    }else return false;
}

void fac_wrap_get_app_version(char *buf, size_t max_len)
{
    char sw_ver[32] = {0};
    snprintf(sw_ver, sizeof(sw_ver), "%s", VERSION_FIRMWARE);
    //get_app_softerware_version(sw_ver);
    strncpy(buf, sw_ver, max_len);

}

int fac_wrap_get_battery_percent(void) { return battery_get_percent(); }
bool fac_wrap_is_battery_charging(void) { return (battery_is_charging() == 1); }

void fac_wrap_led_control(int color_code)
{
    led_off_all(); // Tắt toàn bộ trước
    switch(color_code) {
        case 1: led_on_chan(LED_CH_R); break;
        case 2: led_on_chan(LED_CH_G); break;
        case 3: led_on_chan(LED_CH_B); break;
        default: break; // color_code == 0
    }
    fac_wrap_delay_ms(1000);
    led_off_all();
}

// ------------------- FILE SYSTEM (FSDWNFILE / FSRDFILE) Hiện giờ chưa dùng -------------------
int fac_wrap_fs_write_binary(const char *filename, uint32_t offset, const uint8_t *data, uint32_t len)
{
    FILE *fd = NULL;
    if (offset == 0) fd = fopen(filename, "wb+");
    else fd = fopen(filename, "r+b");
    
    if (fd == NULL) return -1;
    
    fseek(fd, offset, SEEK_SET);
    uint32_t wlen = fwrite(data, 1, len, fd);
    fclose(fd);
    return wlen;
}

long fac_wrap_fs_get_size(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    return (long)st.st_size;
}

static FILE *s_read_fd = NULL;

bool fac_wrap_fs_open_read(const char *path)
{
    if (s_read_fd) fclose(s_read_fd);
    s_read_fd = fopen(path, "rb");
    return (s_read_fd != NULL);
}

int fac_wrap_fs_read_chunk(char *buf, size_t max_len)
{
    if (!s_read_fd) return -1;
    return fread(buf, 1, max_len, s_read_fd);
}

void fac_wrap_fs_close(void)
{
    if (s_read_fd) {
        fclose(s_read_fd);
        s_read_fd = NULL;
    }
}

// ------------------- THIẾT BỊ (SERIAL NUMBER) -------------------
bool fac_wrap_sn_set(const char *sn)
{
    appDevinfoSnErase();
    return (appDevinfoSnSet((char*)sn) == ESP_OK);
}

bool fac_wrap_sn_get(char *buf, size_t max_len)
{
    char *sn = _get_device_sn();
    if (sn == NULL) return false;
    strncpy(buf, sn, max_len);
    return true;
}

// ------------------- MẠNG WIFI -------------------
static bool wifi_hw_woken_up = false;
bool fac_wrap_wifi_test(const char* ssid, const char* pwd, uint32_t timeout_ms)// phần kết nối wifi của DAV
{
    esp_log_level_set("wifi", ESP_LOG_ERROR);
    if(!wifi_hw_woken_up){
        esp_event_loop_create_default();
        esp_netif_create_default_wifi_sta();
        wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
        if (esp_wifi_init(&cfg) != ESP_OK) {
            //factory_core_at_response("Failed to init Wi-Fi driver\r\n");
            return false;
        }
        wifi_hw_woken_up = true;
    }
    esp_wifi_disconnect();
    esp_wifi_stop();
    wifi_config_t wifi_config = {0};
    strncpy((char*)wifi_config.sta.ssid, ssid, sizeof(wifi_config.sta.ssid) -1);
    if (pwd && pwd[0] != '\0') {
        strncpy((char*)wifi_config.sta.password, pwd, sizeof(wifi_config.sta.password) - 1);
        wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
        //factory_core_at_response("nhay vao WIFI_AUTH_WPA2_PSK\r\n");
    }else{
        wifi_config.sta.threshold.authmode = WIFI_AUTH_OPEN;
        //factory_core_at_response("nhay vao WIFI_AUTH_OPEN\r\n");
    }
    if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK) {
        //factory_core_at_response("Failed to set WIFI_MODE_STA\r\n");
        return false;
    }
    if (esp_wifi_set_config(WIFI_IF_STA, &wifi_config) != ESP_OK) {
        //factory_core_at_response("Failed to set Wi-Fi config\r\n");
        return false;
    }
    if (esp_wifi_start() != ESP_OK) {
        //factory_core_at_response("Failed to start Wi-Fi\r\n");
        return false;
    }

    //factory_core_at_response("Connecting to SSID: [%s]...\r\n", ssid);
    if (esp_wifi_connect() != ESP_OK) {
        //factory_core_at_response("Failed to call esp_wifi_connect\r\n");
        return false;
    }

    uint32_t elapsed = 0;
    const uint32_t step_ms = 500;
    while (elapsed < timeout_ms) {
        wifi_ap_record_t ap_info;
        if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
            return true;
        }
        fac_wrap_delay_ms(step_ms);
        elapsed += step_ms;
    }

    esp_wifi_disconnect();
    //factory_core_at_response("Wi-Fi Connection Timeout!\r\n");
    return false;
}

void fac_wrap_wifi_close_test(void){
    esp_wifi_disconnect();
    esp_wifi_stop();
    esp_wifi_restore();
}

bool fac_wrap_wifi_get_csq(int *csq_out)
{
    wifi_ap_record_t ap_info;
    if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
        int rssi = ap_info.rssi;
        if (rssi <= -100) *csq_out = 0;
        else if (rssi >= -50) *csq_out = 31;
        else *csq_out = (rssi + 100) * 31 / 50; 
        return true;
    }
    return false;
}

// ------------------- AUDIO  -------------------
// bool fac_wrap_audio_play(const char *filename)
// {
//     // esp_log_level_set("AUDIO_THREAD", ESP_LOG_ERROR);
//     // esp_log_level_set("SPIFFS_STREAM", ESP_LOG_ERROR);
//     // esp_log_level_set("AUDIO_ELEMENT", ESP_LOG_ERROR);
//     // esp_log_level_set("AUDIO_PIPELINE", ESP_LOG_ERROR);
//     char search_path[128];
//     struct stat st; //là một hàm chuẩn của POSIX dùng để lấy thông tin về một file hoặc thư mục
//     bool file_found = false;

//     const char* folders[] = {
//         "/spiffs",
//         "/spiffs/north_default",
//         "/spiffs/central_default",
//         "/spiffs/south_default",
//         "/spiffs/north_general",
//         "/spiffs/central_general",
//         "/spiffs/south_general"
//     };

//     for (int i = 0; i < sizeof(folders) / sizeof(folders[0]); i++) {
//         snprintf(search_path, sizeof(search_path), "%s/%s", folders[i], filename); //tạo đường dẫn file
//         if (stat(search_path, &st) == 0 && st.st_size > 0) {// stat(đường dẫn file, con trỏ trỏ tới một struct stat-nơi hàm sẽ ghi thông tin của file)
//             file_found = true;
//             break; 
//         }
//     }

//     if (file_found) {
//         audio_player_play_async(search_path, true); // Chạy từ phân vùng nhớ SPIFFS
//         return true;
//     }else return false;
//     // } else {
//     //     Audio_PlayMP3File((char*)filename); // thử chạy file gốc trong mã AT
//     //}
// }

bool fac_wrap_audio_play(const char *filename)
{
    // ============================================================
    // TEMP FACTORY TEST:
    // Hard-code play on.mp3 from /spiffs/north_default
    // Comment out this block when no longer needed.
    // ============================================================
    {
        const char *test_path = "/spiffs/north_default/on.mp3";
        struct stat st;

        if (stat(test_path, &st) == 0 && st.st_size > 0) {
            audio_player_play_async(test_path, true);
            return true;
        }

        return false;
    }

    /*
    // ============================================================
    // GENERAL API:
    // Search filename in all supported voice folders
    // ============================================================
    char search_path[128];
    struct stat st;
    bool file_found = false;

    const char* folders[] = {
        "/spiffs",
        "/spiffs/north_default",
        "/spiffs/central_default",
        "/spiffs/south_default",
        "/spiffs/north_general",
        "/spiffs/central_general",
        "/spiffs/south_general"
    };

    for (int i = 0; i < sizeof(folders) / sizeof(folders[0]); i++) {
        snprintf(search_path, sizeof(search_path),
                 "%s/%s", folders[i], filename);

        if (stat(search_path, &st) == 0 && st.st_size > 0) {
            file_found = true;
            break;
        }
    }

    if (file_found) {
        audio_player_play_async(search_path, true);
        return true;
    }

    return false;
    */
}
void fac_wrap_audio_stop(void)
{
    audio_player_stop();
}