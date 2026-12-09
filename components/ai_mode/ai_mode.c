#include "ai_mode.h"

#include <stddef.h>

#include "nvs.h"
#include "system_log.h"

#define NAMESPACE "ai_cfg"
#define KEY_ENABLED "enabled"
#define KEY_INTERVAL "interval"
#define DEFAULT_INTERVAL 60U
#define MIN_INTERVAL 10U
#define MAX_INTERVAL 3600U

static bool s_enabled = false;
static uint32_t s_interval = DEFAULT_INTERVAL;
static volatile uint32_t s_trigger_seq = 0;

void ai_mode_begin(void) {
    nvs_handle_t handle;
    if (nvs_open(NAMESPACE, NVS_READONLY, &handle) != ESP_OK) return;
    uint8_t enabled = 0;
    if (nvs_get_u8(handle, KEY_ENABLED, &enabled) == ESP_OK) s_enabled = enabled != 0;
    uint32_t interval = 0;
    if (nvs_get_u32(handle, KEY_INTERVAL, &interval) == ESP_OK && interval >= MIN_INTERVAL &&
        interval <= MAX_INTERVAL) {
        s_interval = interval;
    }
    nvs_close(handle);
    slog_printf("[AI] mode restored enabled=%d interval=%us", s_enabled ? 1 : 0,
                (unsigned)s_interval);
}

bool ai_mode_enabled(void) { return s_enabled; }
uint32_t ai_mode_interval_seconds(void) { return s_interval; }
uint32_t ai_mode_trigger_seq(void) { return s_trigger_seq; }

void ai_mode_set_enabled(bool enabled) {
    s_enabled = enabled;
    nvs_handle_t handle;
    if (nvs_open(NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
        nvs_set_u8(handle, KEY_ENABLED, enabled ? 1 : 0);
        nvs_commit(handle);
        nvs_close(handle);
    }
    if (enabled) s_trigger_seq++;
    slog_printf("[AI] mode %s", enabled ? "enabled" : "disabled");
}

void ai_mode_set_interval(uint32_t seconds) {
    if (seconds < MIN_INTERVAL) seconds = MIN_INTERVAL;
    if (seconds > MAX_INTERVAL) seconds = MAX_INTERVAL;
    s_interval = seconds;
    nvs_handle_t handle;
    if (nvs_open(NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
        nvs_set_u32(handle, KEY_INTERVAL, seconds);
        nvs_commit(handle);
        nvs_close(handle);
    }
    slog_printf("[AI] interval=%us", (unsigned)seconds);
}

void ai_mode_request_run(void) { s_trigger_seq++; }
