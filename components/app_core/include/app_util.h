/**
 * @file app_util.h
 * @brief 全工程共用的小工具：可增长字符串、JSON 辅助、时间解析与毫秒计时。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 简易可增长字符串，替代 Arduino String，避免手工拼接时的定长缓冲风险。 */
typedef struct {
    char *data;   // 始终以 '\0' 结尾；容量耗尽时自动扩容
    size_t len;   // 不含结尾 '\0'
    size_t cap;
} sbuf;

void sbuf_init(sbuf *buf);
void sbuf_free(sbuf *buf);
bool sbuf_append(sbuf *buf, const char *text);
bool sbuf_append_len(sbuf *buf, const char *text, size_t length);
bool sbuf_appendf(sbuf *buf, const char *format, ...) __attribute__((format(printf, 2, 3)));
/** 追加一个已转义的 JSON 字符串字面量（自动加双引号）。 */
bool sbuf_append_json_string(sbuf *buf, const char *text);
const char *sbuf_str(const sbuf *buf);

/** 与 Arduino millis() 等价的 32 位毫秒计时（约 49 天回绕）。 */
uint32_t app_millis(void);
/** 与 Arduino micros() 等价的 32 位微秒计时。 */
uint32_t app_micros(void);

/** "HH:MM" -> 当天分钟数（0..1439）。 */
bool parse_time_of_day(const char *text, uint16_t *minute_of_day);
/** 当天分钟数 -> "HH:MM"，缓冲至少 6 字节。 */
void format_time_of_day(uint16_t minute_of_day, char *output, size_t output_size);

/** 把浮点数格式化成 JSON 数字；NAN 输出 null。 */
void json_number(char *output, size_t output_size, float value, unsigned digits);

#ifdef __cplusplus
}
#endif
