#include "app_util.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"

#define SBUF_INITIAL_CAPACITY 128

static bool sbuf_reserve(sbuf *buf, size_t extra) {
    if (buf == NULL) return false;
    const size_t needed = buf->len + extra + 1;  // +1 留给结尾 '\0'
    if (needed <= buf->cap) return true;

    size_t capacity = buf->cap == 0 ? SBUF_INITIAL_CAPACITY : buf->cap;
    while (capacity < needed) capacity *= 2;

    char *grown = realloc(buf->data, capacity);
    if (grown == NULL) return false;
    buf->data = grown;
    buf->cap = capacity;
    if (buf->len == 0) buf->data[0] = '\0';
    return true;
}

void sbuf_init(sbuf *buf) {
    if (buf == NULL) return;
    buf->data = NULL;
    buf->len = 0;
    buf->cap = 0;
    sbuf_reserve(buf, 0);
}

void sbuf_free(sbuf *buf) {
    if (buf == NULL) return;
    free(buf->data);
    buf->data = NULL;
    buf->len = 0;
    buf->cap = 0;
}

bool sbuf_append_len(sbuf *buf, const char *text, size_t length) {
    if (buf == NULL || text == NULL) return false;
    if (!sbuf_reserve(buf, length)) return false;
    memcpy(buf->data + buf->len, text, length);
    buf->len += length;
    buf->data[buf->len] = '\0';
    return true;
}

bool sbuf_append(sbuf *buf, const char *text) {
    return text == NULL ? false : sbuf_append_len(buf, text, strlen(text));
}

bool sbuf_appendf(sbuf *buf, const char *format, ...) {
    if (buf == NULL || format == NULL) return false;
    va_list args;
    va_start(args, format);
    char stack_buffer[192];
    const int needed = vsnprintf(stack_buffer, sizeof(stack_buffer), format, args);
    va_end(args);
    if (needed < 0) return false;
    if ((size_t)needed < sizeof(stack_buffer)) {
        return sbuf_append_len(buf, stack_buffer, (size_t)needed);
    }
    // 超长输出（例如较长的日志正文）改为先测量再一次性写入。
    if (!sbuf_reserve(buf, (size_t)needed)) return false;
    va_start(args, format);
    vsnprintf(buf->data + buf->len, (size_t)needed + 1, format, args);
    va_end(args);
    buf->len += (size_t)needed;
    return true;
}

bool sbuf_append_json_string(sbuf *buf, const char *text) {
    if (!sbuf_append(buf, "\"")) return false;
    if (text != NULL) {
        for (const char *cursor = text; *cursor != '\0'; ++cursor) {
            const unsigned char c = (unsigned char)*cursor;
            switch (c) {
                case '"': if (!sbuf_append(buf, "\\\"")) return false; break;
                case '\\': if (!sbuf_append(buf, "\\\\")) return false; break;
                case '\n': if (!sbuf_append(buf, "\\n")) return false; break;
                case '\r': if (!sbuf_append(buf, "\\r")) return false; break;
                default:
                    // 丢弃控制字符，其余（含 UTF-8 多字节）原样输出。
                    if (c >= 0x20 && !sbuf_append_len(buf, (const char *)&c, 1)) return false;
                    break;
            }
        }
    }
    return sbuf_append(buf, "\"");
}

const char *sbuf_str(const sbuf *buf) {
    return (buf == NULL || buf->data == NULL) ? "" : buf->data;
}

uint32_t app_millis(void) { return (uint32_t)(esp_timer_get_time() / 1000ULL); }

uint32_t app_micros(void) { return (uint32_t)esp_timer_get_time(); }

bool parse_time_of_day(const char *text, uint16_t *minute_of_day) {
    if (text == NULL || minute_of_day == NULL) return false;
    unsigned hour = 0;
    unsigned minute = 0;
    char trailing = '\0';
    if (sscanf(text, "%u:%u%c", &hour, &minute, &trailing) != 2) return false;
    if (hour > 23 || minute > 59) return false;
    *minute_of_day = (uint16_t)(hour * 60U + minute);
    return true;
}

void format_time_of_day(uint16_t minute_of_day, char *output, size_t output_size) {
    if (output == NULL || output_size == 0) return;
    snprintf(output, output_size, "%02u:%02u", minute_of_day / 60U, minute_of_day % 60U);
}

void json_number(char *output, size_t output_size, float value, unsigned digits) {
    if (output == NULL || output_size == 0) return;
    if (isnan(value) || isinf(value)) {
        snprintf(output, output_size, "null");
        return;
    }
    snprintf(output, output_size, "%.*f", (int)digits, (double)value);
}
