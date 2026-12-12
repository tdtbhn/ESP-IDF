#pragma once
#include <stdbool.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#ifdef __cplusplus
extern "C" {
#endif
FILE *fs_fopen(const char *path, const char *mode);
int   fs_fclose(FILE *f);
int   fs_open_count(void);
void  fs_open_dump(const char *why);

// 初始化（惰性），可重复调用
void fs_guard_init(void);

// 阻塞获取互斥
void fs_guard_take(void);

// 带超时获取，返回是否成功
bool fs_guard_take_timeout(TickType_t ticks);

// 释放互斥
void fs_guard_give(void);

#ifdef __cplusplus
}
#endif
