/**
 * @brief Tầng lõi của Factory Mode. Quản lý và xử lý AT Commands.
 * @note Thuần core C
 */

#ifndef FACTORY_CORE_H
#define FACTORY_CORE_H

#include <stdint.h>
#include <stdbool.h>

//Các kiểu lệnh AT
typedef enum{
    AT_CMD_TYPE_EXEC = 0,   // AT+CMD          (Thực thi hành động)
    AT_CMD_TYPE_SET,        // AT+CMD=...    (Cài đặt, gửi tham số)
    AT_CMD_TYPE_READ        // AT+CMD?        (Đọc lấy dữ liệu)
} at_cmd_type_t;

//kiểu dữ liệu trả về của AT_Command
typedef enum {
    AT_RET_OK = 0,              // Xử lý lệnh thành công
    AT_RET_ERROR = -1,          // Lỗi cú pháp hoặc lỗi thực thi
    AT_RET_WAIT_DATA = -2,      // Cần chờ thêm dữ liệu (cho các lệnh truyền file)
    AT_RET_CUSTOM= -3,
    AT_RET_NOTFOUND = -4
} at_ret_t;

//tham số truyền vào của 1 hàm callback
typedef struct {
    at_cmd_type_t type;     // Loại lệnh (READ, SET, EXEC, TEST)
    const char *cmd_name;   // Tên lệnh (Đã loại bỏ "AT+" và các ký tự = ? ở cuối)
    char *params;           // Con trỏ tới chuỗi tham số (NULL nếu không có)
} at_cmd_req_t;

typedef at_ret_t (*at_cmd_handler_t)(at_cmd_req_t *req); //at_cmd_handler_t là con trỏ tự đặt tên cho kiểu dữ liệu mới,
//đặt tên cho kiểu at_ret_t từ giờ trở thành (*at_cmd_handler_t)(const char *param)

typedef struct {
    const char *cmd_name;       // Tên lệnh (VD: "AT+WIFI")
    at_cmd_handler_t handler;   // con trỏ hàm call back xử lý
} factory_at_cmd_table_t;

bool factory_core_check_and_start(const char *flag_path);


bool factory_core_is_active(void);

void factory_core_at_response(const char *fmt, ...);

/**
 * @brief Chuyển chờ nhận dữ liệu nhị phân
 * @param data_len số byte cần nhận
 * @param handler callback để xử lý dữ liệu khi nhận được
 * @param timeout_ms thời gian chờ tối đa 
 * @return 0 nếu chuyển trạng thái thành công, -1 nếu lỗi
 */
//int factory_core_wait_data(uint32_t data_len, at_ret_t (*handler)(const uint8_t *data, uint32_t len), uint32_t timeout_ms);

void factory_core_register_cmds(const factory_at_cmd_table_t *cmd_list, uint32_t count); 
void factory_mode_exit(void);

#endif 