#include "config_store.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "system_log.h"

static const char *kTag = "NVS";

// ---- 命名空间与键名：与 Arduino 版完全一致 ----
static const char *kThresholdNamespace = "envboard";
static const char *kThresholdKey = "thresholds";
static const char *kWifiNamespace = "wifi_config";
static const char *kWifiSsidKey = "ssid";
static const char *kWifiPasswordKey = "password";
static const char *kTimeNamespace = "time_config";
static const char *kNtpServerKey = "ntp_server";
static const char *kBuzzerNamespace = "buzzer_cfg";
static const char *kBuzzerEnabledKey = "enabled";

// ---- 阈值存储格式魔数 ----
static const uint32_t kThresholdsMagic = 0x454E5638;       // "ENV8"
static const uint32_t kLegacyMagicV7 = 0x454E5637;         // "ENV7"
static const uint32_t kLegacyMagicV6 = 0x454E5636;         // "ENV6"
static const uint32_t kLegacyMagicV5 = 0x454E5635;         // "ENV5"

typedef struct {
    float lightHoldPercent;
    float mq135Aqi;
    float temperatureC;
    float humidityPercent;
} LegacyValuesV5;

typedef struct {
    float lightHoldPercent;
    float mq135Aqi;
    float temperatureC;
    float humidityPercent;
    uint16_t lightingStartMinute;
    uint16_t lightingEndMinute;
} LegacyValuesV6;

typedef struct {
    float outdoorLightThresholdPercent;
    float lightHoldPercent;
    float mq135Aqi;
    float temperatureC;
    float humidityPercent;
    uint16_t lightingStartMinute;
    uint16_t lightingEndMinute;
} LegacyValuesV7;

typedef struct {
    uint32_t magic;
    Thresholds values;
    uint32_t checksum;
} StoredThresholds;

typedef struct {
    uint32_t magic;
    LegacyValuesV5 values;
    uint32_t checksum;
} StoredThresholdsV5;

typedef struct {
    uint32_t magic;
    LegacyValuesV6 values;
    uint32_t checksum;
} StoredThresholdsV6;

typedef struct {
    uint32_t magic;
    LegacyValuesV7 values;
    uint32_t checksum;
} StoredThresholdsV7;

static Thresholds s_thresholds;
static SemaphoreHandle_t s_threshold_mutex = NULL;

static uint32_t checksum_bytes(const void *value, size_t size) {
    const uint8_t *bytes = (const uint8_t *)value;
    uint32_t hash = 2166136261UL;
    for (size_t i = 0; i < size; ++i) {
        hash ^= bytes[i];
        hash *= 16777619UL;
    }
    return hash;
}

static bool thresholds_are_valid(const Thresholds *value) {
    return isfinite(value->outdoorLightThresholdPercent) &&
           value->outdoorLightThresholdPercent >= 0.0f && value->outdoorLightThresholdPercent <= 100.0f &&
           isfinite(value->lightHoldPercent) && value->lightHoldPercent >= 0.0f &&
           value->lightHoldPercent <= 100.0f &&
           isfinite(value->mq135Aqi) && value->mq135Aqi >= 0.0f && value->mq135Aqi <= 500.0f &&
           isfinite(value->temperatureC) && value->temperatureC >= 0.0f &&
           value->temperatureC <= 60.0f &&
           isfinite(value->humidityPercent) && value->humidityPercent >= 0.0f &&
           value->humidityPercent <= 100.0f &&
           value->lightingStartMinute < 24U * 60U && value->lightingEndMinute < 24U * 60U &&
           value->fanNoPresenceTimeoutSeconds >= 1U && value->fanNoPresenceTimeoutSeconds <= 86400U &&
           value->lightingNoPresenceTimeoutSeconds >= 1U &&
           value->lightingNoPresenceTimeoutSeconds <= 86400U;
}

void thresholds_defaults(Thresholds *thresholds) {
    if (thresholds == NULL) return;
    thresholds->outdoorLightThresholdPercent = 50.0f;
    thresholds->lightHoldPercent = 50.0f;
    thresholds->mq135Aqi = 100.0f;
    thresholds->temperatureC = 30.0f;
    thresholds->humidityPercent = 60.0f;
    thresholds->lightingStartMinute = 18U * 60U;
    thresholds->lightingEndMinute = 6U * 60U;
    thresholds->fanNoPresenceTimeoutSeconds = 60U;
    thresholds->lightingNoPresenceTimeoutSeconds = 60U;
}

static void log_thresholds(const char *prefix, const Thresholds *t) {
    slog_printf("%s: outdoorLight=%.0f%% lightHold=%.0f%% schedule=%02u:%02u-%02u:%02u AQI=%.0f "
                "T=%.1fC H=%.0f%% fanNoPresence=%us lightNoPresence=%us",
                prefix, (double)t->outdoorLightThresholdPercent, (double)t->lightHoldPercent,
                t->lightingStartMinute / 60U, t->lightingStartMinute % 60U,
                t->lightingEndMinute / 60U, t->lightingEndMinute % 60U,
                (double)t->mq135Aqi, (double)t->temperatureC, (double)t->humidityPercent,
                (unsigned)t->fanNoPresenceTimeoutSeconds,
                (unsigned)t->lightingNoPresenceTimeoutSeconds);
}

static bool read_blob(const char *key, void *buffer, size_t size) {
    nvs_handle_t handle;
    if (nvs_open(kThresholdNamespace, NVS_READONLY, &handle) != ESP_OK) return false;
    size_t length = size;
    const esp_err_t result = nvs_get_blob(handle, key, buffer, &length);
    nvs_close(handle);
    return result == ESP_OK && length == size;
}

static size_t blob_length(const char *key) {
    nvs_handle_t handle;
    if (nvs_open(kThresholdNamespace, NVS_READONLY, &handle) != ESP_OK) return 0;
    size_t length = 0;
    const esp_err_t result = nvs_get_blob(handle, key, NULL, &length);
    nvs_close(handle);
    return result == ESP_OK ? length : 0;
}

bool config_store_init(Thresholds *thresholds) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(kTag, "erasing NVS partition (%s)", esp_err_to_name(err));
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "nvs_flash_init failed: %s", esp_err_to_name(err));
    }
    if (s_threshold_mutex == NULL) s_threshold_mutex = xSemaphoreCreateMutex();

    thresholds_defaults(&s_thresholds);

    bool restored = false;
    const size_t stored_size = blob_length(kThresholdKey);
    if (stored_size == sizeof(StoredThresholds)) {
        StoredThresholds stored;
        if (read_blob(kThresholdKey, &stored, sizeof(stored)) && stored.magic == kThresholdsMagic &&
            stored.checksum == checksum_bytes(&stored.values, sizeof(stored.values)) &&
            thresholds_are_valid(&stored.values)) {
            s_thresholds = stored.values;
            log_thresholds("[NVS] thresholds restored", &s_thresholds);
            restored = true;
        }
    } else if (stored_size == sizeof(StoredThresholdsV7)) {
        StoredThresholdsV7 stored;
        if (read_blob(kThresholdKey, &stored, sizeof(stored)) && stored.magic == kLegacyMagicV7 &&
            stored.checksum == checksum_bytes(&stored.values, sizeof(stored.values))) {
            s_thresholds.outdoorLightThresholdPercent = stored.values.outdoorLightThresholdPercent;
            s_thresholds.lightHoldPercent = stored.values.lightHoldPercent;
            s_thresholds.mq135Aqi = stored.values.mq135Aqi;
            s_thresholds.temperatureC = stored.values.temperatureC;
            s_thresholds.humidityPercent = stored.values.humidityPercent;
            s_thresholds.lightingStartMinute = stored.values.lightingStartMinute;
            s_thresholds.lightingEndMinute = stored.values.lightingEndMinute;
            if (thresholds_are_valid(&s_thresholds)) {
                slog_write("[NVS] migrating ENV7 thresholds with default no-presence timeouts");
                config_store_apply_thresholds(&s_thresholds);
                restored = true;
            }
        }
    } else if (stored_size == sizeof(StoredThresholdsV6)) {
        StoredThresholdsV6 stored;
        if (read_blob(kThresholdKey, &stored, sizeof(stored)) && stored.magic == kLegacyMagicV6 &&
            stored.checksum == checksum_bytes(&stored.values, sizeof(stored.values))) {
            s_thresholds.lightHoldPercent = stored.values.lightHoldPercent;
            s_thresholds.mq135Aqi = stored.values.mq135Aqi;
            s_thresholds.temperatureC = stored.values.temperatureC;
            s_thresholds.humidityPercent = stored.values.humidityPercent;
            s_thresholds.lightingStartMinute = stored.values.lightingStartMinute;
            s_thresholds.lightingEndMinute = stored.values.lightingEndMinute;
            if (thresholds_are_valid(&s_thresholds)) {
                slog_write("[NVS] migrating ENV6 thresholds with default outdoor-light and no-presence settings");
                config_store_apply_thresholds(&s_thresholds);
                restored = true;
            }
        }
    } else if (stored_size == sizeof(StoredThresholdsV5)) {
        StoredThresholdsV5 stored;
        if (read_blob(kThresholdKey, &stored, sizeof(stored)) && stored.magic == kLegacyMagicV5 &&
            stored.checksum == checksum_bytes(&stored.values, sizeof(stored.values))) {
            s_thresholds.lightHoldPercent = stored.values.lightHoldPercent;
            s_thresholds.mq135Aqi = stored.values.mq135Aqi;
            s_thresholds.temperatureC = stored.values.temperatureC;
            s_thresholds.humidityPercent = stored.values.humidityPercent;
            if (thresholds_are_valid(&s_thresholds)) {
                slog_write("[NVS] migrating ENV5 thresholds with default lighting schedule, outdoor-light and "
                           "no-presence settings");
                config_store_apply_thresholds(&s_thresholds);
                restored = true;
            }
        }
    }
    if (!restored) slog_write("[NVS] no valid saved thresholds; using defaults");
    if (thresholds != NULL) *thresholds = s_thresholds;
    return restored;
}

void config_store_get_thresholds(Thresholds *out) {
    if (out == NULL) return;
    if (s_threshold_mutex != NULL) xSemaphoreTake(s_threshold_mutex, portMAX_DELAY);
    *out = s_thresholds;
    if (s_threshold_mutex != NULL) xSemaphoreGive(s_threshold_mutex);
}

bool config_store_apply_thresholds(const Thresholds *thresholds) {
    if (thresholds == NULL) return false;
    const StoredThresholds stored = {
        .magic = kThresholdsMagic,
        .values = *thresholds,
        .checksum = checksum_bytes(thresholds, sizeof(*thresholds)),
    };

    nvs_handle_t handle;
    if (nvs_open(kThresholdNamespace, NVS_READWRITE, &handle) != ESP_OK) {
        slog_write("[NVS] ERROR: cannot open envboard namespace");
        return false;
    }
    const esp_err_t result = nvs_set_blob(handle, kThresholdKey, &stored, sizeof(stored));
    const esp_err_t commit = result == ESP_OK ? nvs_commit(handle) : result;
    nvs_close(handle);
    if (commit != ESP_OK) {
        slog_write("[NVS] ERROR: threshold save failed");
        return false;
    }
    if (s_threshold_mutex != NULL) xSemaphoreTake(s_threshold_mutex, portMAX_DELAY);
    s_thresholds = *thresholds;
    if (s_threshold_mutex != NULL) xSemaphoreGive(s_threshold_mutex);
    log_thresholds("[NVS] thresholds saved", thresholds);
    return true;
}

bool config_store_load_wifi(char *ssid, size_t ssid_size, char *password, size_t password_size) {
    if (ssid == NULL || password == NULL || ssid_size == 0 || password_size == 0) return false;
    ssid[0] = '\0';
    password[0] = '\0';
    nvs_handle_t handle;
    if (nvs_open(kWifiNamespace, NVS_READONLY, &handle) != ESP_OK) return false;
    size_t length = ssid_size;
    if (nvs_get_str(handle, kWifiSsidKey, ssid, &length) != ESP_OK) ssid[0] = '\0';
    length = password_size;
    if (nvs_get_str(handle, kWifiPasswordKey, password, &length) != ESP_OK) password[0] = '\0';
    nvs_close(handle);
    return ssid[0] != '\0';
}

bool config_store_save_wifi(const char *ssid, const char *password) {
    if (ssid == NULL || password == NULL) return false;
    nvs_handle_t handle;
    if (nvs_open(kWifiNamespace, NVS_READWRITE, &handle) != ESP_OK) return false;
    esp_err_t result = nvs_set_str(handle, kWifiSsidKey, ssid);
    if (result == ESP_OK) result = nvs_set_str(handle, kWifiPasswordKey, password);
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    return result == ESP_OK;
}

void config_store_clear_wifi(void) {
    nvs_handle_t handle;
    if (nvs_open(kWifiNamespace, NVS_READWRITE, &handle) != ESP_OK) return;
    nvs_erase_all(handle);
    nvs_commit(handle);
    nvs_close(handle);
}

void config_store_load_ntp(char *server, size_t size) {
    if (server == NULL || size == 0) return;
    snprintf(server, size, "pool.ntp.org");
    nvs_handle_t handle;
    if (nvs_open(kTimeNamespace, NVS_READONLY, &handle) != ESP_OK) return;
    size_t length = size;
    if (nvs_get_str(handle, kNtpServerKey, server, &length) != ESP_OK || server[0] == '\0') {
        snprintf(server, size, "pool.ntp.org");
    }
    nvs_close(handle);
}

bool config_store_save_ntp(const char *server) {
    if (server == NULL) return false;
    nvs_handle_t handle;
    if (nvs_open(kTimeNamespace, NVS_READWRITE, &handle) != ESP_OK) return false;
    esp_err_t result = nvs_set_str(handle, kNtpServerKey, server);
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    return result == ESP_OK;
}

bool config_store_load_buzzer_enabled(void) {
    nvs_handle_t handle;
    if (nvs_open(kBuzzerNamespace, NVS_READONLY, &handle) != ESP_OK) return true;
    uint8_t stored = 1;
    if (nvs_get_u8(handle, kBuzzerEnabledKey, &stored) != ESP_OK) stored = 1;
    nvs_close(handle);
    return stored != 0;
}

bool config_store_save_buzzer_enabled(bool enabled) {
    nvs_handle_t handle;
    if (nvs_open(kBuzzerNamespace, NVS_READWRITE, &handle) != ESP_OK) return false;
    esp_err_t result = nvs_set_u8(handle, kBuzzerEnabledKey, enabled ? 1 : 0);
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    return result == ESP_OK;
}
