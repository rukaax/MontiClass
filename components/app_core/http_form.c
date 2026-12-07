#include "http_form.h"

#include <stdlib.h>
#include <string.h>

/** 阈值、执行器等请求的正文都很短，512 字节足够容纳全部参数。 */
#define HTTP_FORM_MAX_BODY 512

bool http_form_read_body(httpd_req_t *request, char *buffer, size_t buffer_size,
                         size_t *out_length) {
    if (request == NULL || buffer == NULL || buffer_size == 0) return false;
    if (request->content_len <= 0 || request->content_len >= (int)buffer_size) {
        buffer[0] = '\0';
        if (out_length != NULL) *out_length = 0;
        return false;
    }
    size_t remaining = (size_t)request->content_len;
    size_t offset = 0;
    while (remaining > 0) {
        const int received = httpd_req_recv(request, buffer + offset, remaining);
        if (received <= 0) {
            buffer[offset] = '\0';
            if (out_length != NULL) *out_length = offset;
            return false;
        }
        offset += (size_t)received;
        remaining -= (size_t)received;
    }
    buffer[offset] = '\0';
    if (out_length != NULL) *out_length = offset;
    return true;
}

void http_url_decode(const char *encoded, char *decoded, size_t decoded_size) {
    if (decoded == NULL || decoded_size == 0) return;
    size_t written = 0;
    if (encoded != NULL) {
        for (size_t i = 0; encoded[i] != '\0' && written + 1 < decoded_size; ++i) {
            const char c = encoded[i];
            if (c == '+') {
                decoded[written++] = ' ';
            } else if (c == '%' && encoded[i + 1] != '\0' && encoded[i + 2] != '\0') {
                char hex[3] = {encoded[i + 1], encoded[i + 2], '\0'};
                char *end = NULL;
                const long value = strtol(hex, &end, 16);
                if (end == hex + 2) {
                    decoded[written++] = (char)value;
                    i += 2;
                } else {
                    decoded[written++] = c;
                }
            } else {
                decoded[written++] = c;
            }
        }
    }
    decoded[written] = '\0';
}

bool http_form_get(const char *body, const char *key, char *out, size_t out_size) {
    if (body == NULL || key == NULL) return false;
    const size_t key_length = strlen(key);
    const char *cursor = body;
    while (*cursor != '\0') {
        const char *end = strchr(cursor, '&');
        const size_t item_length = end == NULL ? strlen(cursor) : (size_t)(end - cursor);
        if (item_length > key_length && strncmp(cursor, key, key_length) == 0 &&
            cursor[key_length] == '=') {
            char encoded[HTTP_FORM_MAX_BODY];
            const size_t value_length = item_length - key_length - 1;
            const size_t copy = value_length < sizeof(encoded) ? value_length : sizeof(encoded) - 1;
            memcpy(encoded, cursor + key_length + 1, copy);
            encoded[copy] = '\0';
            http_url_decode(encoded, out, out_size);
            return true;
        }
        if (end == NULL) break;
        cursor = end + 1;
    }
    if (out != NULL && out_size > 0) out[0] = '\0';
    return false;
}

bool http_form_has(const char *body, const char *key) {
    char value[HTTP_FORM_MAX_BODY];
    return http_form_get(body, key, value, sizeof(value));
}

bool http_form_value(httpd_req_t *request, const char *key, char *out, size_t out_size) {
    char body[HTTP_FORM_MAX_BODY];
    if (!http_form_read_body(request, body, sizeof(body), NULL)) return false;
    return http_form_get(body, key, out, out_size);
}
