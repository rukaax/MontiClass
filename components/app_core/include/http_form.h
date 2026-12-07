/**
 * @file http_form.h
 * @brief esp_http_server 的 application/x-www-form-urlencoded 参数解析。
 *
 * Arduino 版 WebServer 自带 arg()/hasArg()，ESP-IDF 的 httpd 只提供原始字节流，
 * 因此这里实现同样的读取与解码逻辑，供配网页、阈值页、执行器页和上报页共用。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 读取请求正文到调用的缓冲区（自动补 '\0'），超出容量返回 false。 */
bool http_form_read_body(httpd_req_t *request, char *buffer, size_t buffer_size, size_t *out_length);

/** URL 解码（'+' -> 空格，%XX -> 字节）。 */
void http_url_decode(const char *encoded, char *decoded, size_t decoded_size);

/** 在已读取的正文中查找键；存在则把解码后的值写入 out。 */
bool http_form_get(const char *body, const char *key, char *out, size_t out_size);

/** 只判断键是否存在（允许空值）。 */
bool http_form_has(const char *body, const char *key);

/** 便捷组合：读取正文并直接取一个键的值。 */
bool http_form_value(httpd_req_t *request, const char *key, char *out, size_t out_size);

#ifdef __cplusplus
}
#endif
