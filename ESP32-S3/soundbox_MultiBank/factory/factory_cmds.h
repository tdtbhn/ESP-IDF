/**
 * @file factory_cmds.h
 * @brief Định nghĩa các lệnh AT.
 */

#ifndef FACTORY_CMDS_H
#define FACTORY_CMDS_H

/**
 * @brief Khởi tạo và đăng ký toàn bộ tập lệnh AT cho Factory Mode
 */
void factory_cmds_init(void);
void factory_at_btn_hook(int btn_id, int state);


#endif 