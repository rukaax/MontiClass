/**
 * @file system_log.h
 * @brief 与 Arduino 版一致的内存环形日志：串口 + WebUI 同时可见，重启后清空。
 */
#pragma once

#include "app_util.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SYSTEM_LOG_CAPACITY 48
#define SYSTEM_LOG_MAX_LINE 192

void slog_init(void);
void slog_write(const char *message);
void slog_printf(const char *format, ...) __attribute__((format(printf, 1, 2)));
/** 把日志序列化成 JSON 数组写入 out。 */
void slog_json(sbuf *out);
void slog_clear(void);

#ifdef __cplusplus
}
#endif
