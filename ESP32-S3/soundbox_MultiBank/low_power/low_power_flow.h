#pragma once
#include "sdkconfig.h"
#include "esp_err.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// 初始化低功耗运行所需：GPIO唤醒、Wi‑Fi省电、PM配置、LED心跳
esp_err_t lp_flow_init(bool enable_led_heartbeat);

// 在Wi‑Fi拿到IP、MQTT即将连接后调用，进入“可低功耗在线”状态
esp_err_t lp_flow_enter_online_low_power(void);

// 业务繁忙（播放/下载）时调用，屏蔽轻睡；完成后调用释放
void lp_flow_lock_busy(void);
void lp_flow_unlock_busy(void);

// 结束心跳等资源（可选）
void lp_flow_deinit(void);

// 在进入Light Sleep前调用，启用GPIO唤醒中断
void lp_flow_enable_wakeup(void);

#ifdef __cplusplus
}
#endif
