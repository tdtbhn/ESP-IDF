
/**
 * @file factory_core.c
 * @brief phân tích cú pháp AT và vòng lặp chính của Factory Mode. Thuần C
 */

#include "factory_core.h"
#include "factory_wrap.h"
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include "app_process.h"
#include "power_ctrl.h"
#include "led_task.h"
//include cho QueueHandle_t
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

extern QueueHandle_t btn_q;
#define AT_MAX_CMD_LENGTH       128  // Chiều dài tối đa 1 dòng lệnh AT
#define AT_RX_BUFFER_SIZE       256  // Kích thước buffer đọc từ Serial

static const char *TAG = "FAC_CORE";

// Quản lý Trạng tháo
static bool s_is_factory_mode = false;
static char s_flag_path[64] = {0};

//Quản lý AT command
static const factory_at_cmd_table_t *s_cmd_list = NULL;
static uint32_t s_cmd_count = 0;
at_cmd_type_t *cmd_type = NULL;

//Bộ đệm thay malloc
static char s_at_cmd_buffer[AT_MAX_CMD_LENGTH];
static uint32_t s_at_buf_idx = 0;

// Các biến quản lý trạng thái tải file nhị phân
// //static bool s_is_waiting_data = false;
// static uint32_t s_wait_data_len = 0;
// static uint32_t s_received_data_len = 0;
// static at_ret_t (*s_data_handler)(const uint8_t *data, uint32_t len) = NULL;


// int factory_core_wait_data(uint32_t data_len, at_ret_t (*handler)(const uint8_t *data, uint32_t len), uint32_t timeout_ms) 
// {
//     if (data_len == 0 || handler == NULL) return -1;
    
//     s_wait_data_len = data_len;
//     s_received_data_len = 0;
//     s_data_handler = handler;
//     s_is_waiting_data = true;
    
//     // In ra ký tự '>' báo hiệu cho tool phía máy tính biết thiết bị đã sẵn sàng nhận Raw Data
//     factory_core_at_response("\r\n> ");
//     return 0;
// }

/**
 * @brief Xử lý một chuỗi lệnh AT hoàn chỉnh (khi đã nhận đủ \r hoặc \n)
 */
static void prv_process_at_command(char *cmd_str)
{
    // Loại bỏ các ký tự \r\n
    size_t len = strlen(cmd_str);
    while (len > 0 && (cmd_str[len - 1] == '\r' || cmd_str[len - 1] == '\n' || cmd_str[len - 1] == ' ')) {
        cmd_str[--len] = '\0'; //ngược lại với ++i, nghĩa là giảm len đi 1 rồi mới gán \0
    }

    if (len == 0) return; // Chuỗi rỗng

    // Chỉ phản hồi OK nếu gõ mỗi chữ "AT"
    if (strcasecmp(cmd_str, "AT") == 0) {//không phân biệt hoa/ thường
        factory_core_at_response("OK\r\n");
        return;
    }
    at_cmd_type_t cmd_type = AT_CMD_TYPE_EXEC; // Mặc định ban đầu là EXEC
    char *param_ptr = NULL;                    // Biến giữ địa chỉ bắt đầu của tham số

    if (cmd_str[len - 1] == '?') {
        cmd_str[len - 1] = '\0'; // Cắt bỏ dấu từ dấu ? 
        cmd_type = AT_CMD_TYPE_READ;
    }
    else {
        char *equal_sign = strchr(cmd_str, '=');
        if (equal_sign != NULL) {
            *equal_sign = '\0';         
            param_ptr = equal_sign + 1; 
            cmd_type = AT_CMD_TYPE_SET;
        }
    }

    at_cmd_req_t cmd_req;
    bool cmd_found = false;
    for (uint32_t i = 0; i < s_cmd_count; i++) {
        if (strcasecmp(cmd_str, s_cmd_list[i].cmd_name) == 0) {
            cmd_found = true;
            cmd_req.cmd_name = cmd_str; 
            cmd_req.type = cmd_type;  

            switch (cmd_type) {
                case AT_CMD_TYPE_EXEC:
                    cmd_req.params = NULL;
                    break; 

                case AT_CMD_TYPE_SET:
                    cmd_req.params = param_ptr; 
                    break; 

                case AT_CMD_TYPE_READ:
                    cmd_req.params = NULL;
                    break; 
            }
            // Gọi hàm xử lý 
            if (s_cmd_list[i].handler != NULL) {
                at_ret_t ret = s_cmd_list[i].handler(&cmd_req);
                
                // Trả về kết quả
                if (ret == AT_RET_OK) {
                    factory_core_at_response("OK\r\n");
                } else if (ret == AT_RET_ERROR) {
                    factory_core_at_response("ERROR\r\n");
                }
            }
            break;
        }
    }

    if (!cmd_found) {
        factory_core_at_response("+CME ERROR: UNKNOWN_COMMAND\r\n");
    }
}

/**
 * @brief Task chính nghe dữ liệu từ Serial liên tục
 */
static void prv_factory_rx_task(void *arg)
{
    (void)arg;
    uint8_t rx_buf[AT_RX_BUFFER_SIZE];

    fac_wrap_log_i(TAG, "AT Parser Task started.");

    while (1) {
        int rx_len = fac_wrap_serial_read(rx_buf, sizeof(rx_buf) - 1, 50);
        
        if (rx_len > 0) {
            // if (s_is_waiting_data) {
            //     // Xác định số byte còn thiếu
            //     uint32_t bytes_needed = s_wait_data_len - s_received_data_len;
            //     uint32_t bytes_to_process = (rx_len > bytes_needed) ? bytes_needed : rx_len;
                
            //     // Đẩy thẳng mảng byte thô vào hàm callback (ở đây là prv_file_write_handler)
            //     if (s_data_handler != NULL) {
            //         s_data_handler((const uint8_t *)rx_buf, bytes_to_process);
            //     }
                
            //     s_received_data_len += bytes_to_process;
                
            //     // Nếu đã nhận đủ số lượng byte mong muốn
            //     if (s_received_data_len >= s_wait_data_len) {
            //         s_is_waiting_data = false; // Thoát chế độ chờ dữ liệu
            //         factory_core_at_response("\r\nOK\r\n");
            //     }
            
            //     continue;
            // }
            
            // Xử lý lệnh AT
            for (int i = 0; i < rx_len; i++) {
                char c = (char)rx_buf[i];

                if (c == '\b' || c == 127) {
                    if (s_at_buf_idx > 0) s_at_buf_idx--;
                    continue;
                }

                if (c == '\r' || c == '\n') {
                    if (s_at_buf_idx > 0) {
                        s_at_cmd_buffer[s_at_buf_idx] = '\0';
                        prv_process_at_command(s_at_cmd_buffer);//truyền vào đây là command hoàn chỉnh
                        s_at_buf_idx = 0;
                    }
                } else {
                    if (s_at_buf_idx < AT_MAX_CMD_LENGTH - 1) {
                        s_at_cmd_buffer[s_at_buf_idx++] = c;
                    } else {
                        fac_wrap_log_e(TAG, "AT Command buffer overflow!");
                        s_at_buf_idx = 0;
                    }
                }
            }
        }
    }
}

/* 
CÁC HÀM API PUBLIC
 */

void factory_core_register_cmds(const factory_at_cmd_table_t *cmd_list, uint32_t count)
{
    s_cmd_list = cmd_list;
    s_cmd_count = count;
}

void factory_core_at_response(const char *fmt, ...)
{
    static char res_buf[512]; 
    va_list args; //tạo một biến để quản lý các tham số phía sau
    
    va_start(args, fmt);// hàm C thuộc stdarg.h, bắt đầu đọc các tham số nằm sau fmt
    int len = vsnprintf(res_buf, sizeof(res_buf), fmt, args); //lấy chuỗi format fmt, lấy tất cả tham số trong args, rồi tạo thành một chuỗi hoàn chỉnh và ghi vào res_buf
    va_end(args);

    if (len > 0) {
        fac_wrap_serial_write((const uint8_t *)res_buf, (uint32_t)len);
    }
}

bool factory_core_check_and_start(const char *flag_path)
{
    if (flag_path) {
        strncpy(s_flag_path, flag_path, sizeof(s_flag_path) - 1);
    }

    if (!fac_wrap_fs_flag_exists(s_flag_path)) {
        fac_wrap_log_i(TAG, "No factory flag found, proceeding to normal boot.");
        return false;
    }
    fac_wrap_log_w(TAG, "FACTORY MODE FLAG DETECTED. Entering engineering mode.");
    // Set the mode before the process task can consume queued events.
    s_is_factory_mode = true;
    power_hold_set(true);
    led_task_post(LED_EVT_FACTORY_ENTER);
    app_process_start(btn_q);

    // Khởi tạo phần cứng Serial
    if (fac_wrap_serial_init() != 0) {
        fac_wrap_log_e(TAG, "Failed to init serial port.");
    }

    // Tạo Task phân tách lệnh AT
    if (!fac_wrap_task_create(prv_factory_rx_task, "fac_rx_task", 4096, 5)) {
        fac_wrap_log_e(TAG, "Failed to create AT Parser Task.");
    }

    while (1) {
        // fac_wrap_led_control(1); //Led màu đỏ
        // fac_wrap_delay_ms(500);
        
        // fac_wrap_led_control(2); //Led màu xanh lá
        // fac_wrap_delay_ms(500);
        
        fac_wrap_led_control(3); //Led màu xanh dương
        fac_wrap_delay_ms(1000);
    }

    return true; // Thực tế sẽ không bao giờ thoát khỏi vòng lặp while trên
}

bool factory_core_is_active(void)
{
    return s_is_factory_mode;
}

void factory_mode_exit(void)
{
    fac_wrap_log_w(TAG, "Exiting Factory Mode...");
    
    // Xóa cờ trong hệ thống file thông qua lớp wrap
    if (s_flag_path[0] != '\0') {
       fac_wrap_fs_flag_remove(s_flag_path);
    }
    
    fac_wrap_led_control(0);
    fac_wrap_system_poweroff();
}