#include "system_log.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *kTag = "app";
static char s_entries[SYSTEM_LOG_CAPACITY][SYSTEM_LOG_MAX_LINE + 1];
static uint8_t s_count = 0;
static uint8_t s_next = 0;
static SemaphoreHandle_t s_mutex = NULL;

void slog_init(void) {
    if (s_mutex == NULL) s_mutex = xSemaphoreCreateMutex();
}

void slog_write(const char *message) {
    if (message == NULL) return;
    ESP_LOGI(kTag, "%s", message);

    if (s_mutex == NULL) slog_init();
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(50)) != pdTRUE) return;
    strncpy(s_entries[s_next], message, SYSTEM_LOG_MAX_LINE);
    s_entries[s_next][SYSTEM_LOG_MAX_LINE] = '\0';
    s_next = (uint8_t)((s_next + 1) % SYSTEM_LOG_CAPACITY);
    if (s_count < SYSTEM_LOG_CAPACITY) ++s_count;
    xSemaphoreGive(s_mutex);
}

void slog_printf(const char *format, ...) {
    char buffer[SYSTEM_LOG_MAX_LINE + 1];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    slog_write(buffer);
}

void slog_json(sbuf *out) {
    if (out == NULL) return;
    if (s_mutex != NULL) xSemaphoreTake(s_mutex, portMAX_DELAY);
    sbuf_append(out, "[");
    const uint8_t start = s_count == SYSTEM_LOG_CAPACITY ? s_next : 0;
    for (uint8_t i = 0; i < s_count; ++i) {
        if (i != 0) sbuf_append(out, ",");
        const uint8_t index = (uint8_t)((start + i) % SYSTEM_LOG_CAPACITY);
        sbuf_append(out, "{\"line\":");
        sbuf_append_json_string(out, s_entries[index]);
        sbuf_append(out, "}");
    }
    sbuf_append(out, "]");
    if (s_mutex != NULL) xSemaphoreGive(s_mutex);
}

void slog_clear(void) {
    if (s_mutex == NULL) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    memset(s_entries, 0, sizeof(s_entries));
    s_count = 0;
    s_next = 0;
    xSemaphoreGive(s_mutex);
}
