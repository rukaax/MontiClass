#include "reporter.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "app_util.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_tls_errors.h"
#include "http_form.h"
#include "nvs.h"
#include "rtc_clock.h"
#include "system_log.h"

static const char *kTag = "REPORT";

// ---- 编译期常量 ----
#define DEFAULT_REPORT_INTERVAL_MS 10000U
#define DEFAULT_HEARTBEAT_INTERVAL_MS 60000U
#define LOG_CAPACITY 12
#define SUCCESS_LOG_CAPACITY 5
#define MAX_BASE_URL_LENGTH 240
#define MAX_TOKEN_LENGTH 512
#define MAX_LOG_RESPONSE_LENGTH 256
#define MAX_SUCCESS_LOG_RESPONSE_LENGTH 64
#define MIN_REPORT_INTERVAL_MS 1000U
#define MAX_INTERVAL_MS 86400000UL
#define CONNECT_TIMEOUT_MS 1500
#define IO_TIMEOUT_MS 2000
#define TIME_SYNC_WARNING_MS 20000
#define MINIMUM_VALID_EPOCH 1704067200  // 2024-01-01 UTC

// 传输层错误码：与 Arduino 版保持同一套负数约定，方便沿用现有排查文档。
#define TRANSPORT_CONNECTION_FAILED (-1)
#define TRANSPORT_WRITE_FAILED (-3)
#define TRANSPORT_INVALID_RESPONSE (-9)
#define TRANSPORT_READ_TIMEOUT (-11)
#define TRANSPORT_TIME_UNAVAILABLE (-13)

// ---- NVS ----
static const char *kNamespace = "report_cfg";
static const char *kBaseUrlKey = "base_url";
static const char *kTokenKey = "token";
static const char *kReportIntervalKey = "report_ms";
static const char *kHeartbeatIntervalKey = "heartbeat_ms";
static const char *kObsoleteHeadersKey = "headers";
static const char *kObsoleteRequestTemplateKey = "request_tpl";

typedef struct {
    uint32_t time_ms;
    int code;
    char kind[12];
    char response[MAX_LOG_RESPONSE_LENGTH + 1];
    size_t request_bytes;
} LogEntry;

static httpd_handle_t s_server = NULL;
static char s_base_url[MAX_BASE_URL_LENGTH + 1];
static char s_token[MAX_TOKEN_LENGTH + 1];
static char s_device_id[32];
static uint32_t s_report_interval_ms = DEFAULT_REPORT_INTERVAL_MS;
static uint32_t s_heartbeat_interval_ms = DEFAULT_HEARTBEAT_INTERVAL_MS;
static uint32_t s_last_report_ms = 0;
static uint32_t s_last_heartbeat_ms = 0;
static int s_last_http_code = 0;
static bool s_report_attempted = false;
static bool s_heartbeat_attempted = false;
static bool s_manual_requested = false;
static bool s_has_data_upload = false;
static bool s_has_heartbeat_upload = false;
static uint32_t s_last_data_upload_ms = 0;
static uint32_t s_last_heartbeat_upload_ms = 0;
static bool s_time_sync_started = false;
static bool s_time_sync_failure_logged = false;
static bool s_time_sync_complete_logged = false;
static uint32_t s_time_sync_started_ms = 0;
static uint32_t s_upload_not_before_ms = 0;
static bool s_link_up = false;
static LogEntry s_logs[LOG_CAPACITY];
static uint8_t s_log_count = 0;

typedef struct {
    char host[128];
    uint16_t port;
    char host_header[140];
    char path[MAX_BASE_URL_LENGTH + 16];
    bool secure;
} ParsedUrl;

static bool successful_http_code(int code) { return code >= 200 && code < 300; }

static bool parse_interval_seconds(const char *text, uint32_t minimum_seconds,
                                   uint32_t *milliseconds) {
    if (text == NULL || text[0] == '\0') return false;
    char *end = NULL;
    const unsigned long seconds = strtoul(text, &end, 10);
    if (end == text || *end != '\0' || seconds < minimum_seconds ||
        seconds > (MAX_INTERVAL_MS / 1000UL)) {
        return false;
    }
    *milliseconds = (uint32_t)(seconds * 1000UL);
    return true;
}

/** 解析 http(s):// 地址，拆分 host / port / Host 头 / path。 */
static bool parse_http_url(const char *value, ParsedUrl *out) {
    if (value == NULL || out == NULL) return false;
    memset(out, 0, sizeof(*out));

    size_t scheme_length = 0;
    if (strncasecmp(value, "https://", 8) == 0) {
        out->secure = true;
        scheme_length = 8;
    } else if (strncasecmp(value, "http://", 7) == 0) {
        out->secure = false;
        scheme_length = 7;
    } else {
        return false;
    }

    const size_t length = strlen(value);
    if (length > MAX_BASE_URL_LENGTH || length <= scheme_length) return false;
    for (size_t i = 0; i < length; ++i) {
        const unsigned char c = (unsigned char)value[i];
        if (c < 0x20 || c == ' ' || c == '"' || c == '\\' || c == '?' || c == '#') return false;
    }

    const char *authority_start = value + scheme_length;
    const char *path_start = strchr(authority_start, '/');
    const size_t authority_length =
        path_start == NULL ? strlen(authority_start) : (size_t)(path_start - authority_start);
    if (authority_length == 0 || authority_length >= sizeof(out->host_header)) return false;
    if (memchr(authority_start, '@', authority_length) != NULL) return false;

    memcpy(out->host_header, authority_start, authority_length);
    out->host_header[authority_length] = '\0';
    out->port = out->secure ? 443 : 80;

    if (out->host_header[0] == '[') {
        // IPv6 字面量：[addr] 或 [addr]:port
        const char *closing = strchr(out->host_header, ']');
        if (closing == NULL || closing == out->host_header + 1) return false;
        const size_t host_length = (size_t)(closing - out->host_header - 1);
        if (host_length >= sizeof(out->host)) return false;
        memcpy(out->host, out->host_header + 1, host_length);
        out->host[host_length] = '\0';
        if (closing[1] != '\0') {
            if (closing[1] != ':') return false;
            const unsigned long port = strtoul(closing + 2, NULL, 10);
            if (port == 0 || port > 65535) return false;
            out->port = (uint16_t)port;
        }
    } else {
        const char *colon = strrchr(out->host_header, ':');
        if (colon != NULL) {
            if (strchr(out->host_header, ':') != colon) return false;  // 只允许一个冒号
            const size_t host_length = (size_t)(colon - out->host_header);
            if (host_length == 0 || host_length >= sizeof(out->host)) return false;
            memcpy(out->host, out->host_header, host_length);
            out->host[host_length] = '\0';
            const unsigned long port = strtoul(colon + 1, NULL, 10);
            if (port == 0 || port > 65535) return false;
            out->port = (uint16_t)port;
        } else {
            if (authority_length >= sizeof(out->host)) return false;
            memcpy(out->host, out->host_header, authority_length + 1);
        }
    }
    if (out->host[0] == '\0') return false;

    if (path_start == NULL || path_start[0] == '\0') {
        snprintf(out->path, sizeof(out->path), "/reports");
    } else {
        snprintf(out->path, sizeof(out->path), "%s", path_start);
        const size_t path_length = strlen(out->path);
        const size_t suffix_length = 8;  // "/reports"
        if (path_length < suffix_length ||
            strcmp(out->path + path_length - suffix_length, "/reports") != 0) {
            strncat(out->path, "/reports", sizeof(out->path) - strlen(out->path) - 1);
        }
    }
    return true;
}

static bool valid_base_url(const char *value) {
    ParsedUrl parsed;
    return parse_http_url(value, &parsed);
}

static bool valid_token(const char *value) {
    if (value == NULL) return true;
    const size_t length = strlen(value);
    if (length > MAX_TOKEN_LENGTH) return false;
    for (size_t i = 0; i < length; ++i) {
        const unsigned char c = (unsigned char)value[i];
        if (c < 0x20 || c == 0x7F) return false;
    }
    return true;
}

static void append_log(const char *kind, int code, const char *response, size_t request_bytes) {
    const bool success = successful_http_code(code);
    uint8_t success_count = 0;
    int oldest_success = -1;
    for (uint8_t i = 0; i < s_log_count; ++i) {
        if (successful_http_code(s_logs[i].code)) {
            if (oldest_success < 0) oldest_success = i;
            ++success_count;
        }
    }

    if (success && success_count >= SUCCESS_LOG_CAPACITY) {
        for (uint8_t i = (uint8_t)oldest_success; i + 1 < s_log_count; ++i) s_logs[i] = s_logs[i + 1];
        --s_log_count;
    } else if (s_log_count >= LOG_CAPACITY) {
        if (oldest_success >= 0) {
            for (uint8_t i = (uint8_t)oldest_success; i + 1 < s_log_count; ++i) {
                s_logs[i] = s_logs[i + 1];
            }
            --s_log_count;
        } else if (success) {
            return;  // 满且全是失败记录时，新成功记录直接丢弃，保留错误排查信息
        } else {
            for (uint8_t i = 0; i + 1 < s_log_count; ++i) s_logs[i] = s_logs[i + 1];
            --s_log_count;
        }
    }

    LogEntry *entry = &s_logs[s_log_count++];
    entry->time_ms = app_millis();
    entry->code = code;
    snprintf(entry->kind, sizeof(entry->kind), "%s", kind == NULL ? "" : kind);
    const size_t limit = success ? MAX_SUCCESS_LOG_RESPONSE_LENGTH : MAX_LOG_RESPONSE_LENGTH;
    snprintf(entry->response, sizeof(entry->response), "%s", response == NULL ? "" : response);
    if (strlen(entry->response) > limit) entry->response[limit] = '\0';
    entry->request_bytes = request_bytes;
}

static bool load_configuration(void) {
    nvs_handle_t handle;
    if (nvs_open(kNamespace, NVS_READWRITE, &handle) != ESP_OK) return false;
    size_t length = sizeof(s_base_url);
    if (nvs_get_str(handle, kBaseUrlKey, s_base_url, &length) != ESP_OK) s_base_url[0] = '\0';
    length = sizeof(s_token);
    if (nvs_get_str(handle, kTokenKey, s_token, &length) != ESP_OK) s_token[0] = '\0';
    uint32_t value = 0;
    s_report_interval_ms = nvs_get_u32(handle, kReportIntervalKey, &value) == ESP_OK
                               ? value
                               : DEFAULT_REPORT_INTERVAL_MS;
    s_heartbeat_interval_ms = nvs_get_u32(handle, kHeartbeatIntervalKey, &value) == ESP_OK
                                  ? value
                                  : DEFAULT_HEARTBEAT_INTERVAL_MS;
    nvs_erase_key(handle, kObsoleteHeadersKey);
    nvs_erase_key(handle, kObsoleteRequestTemplateKey);
    nvs_commit(handle);
    nvs_close(handle);

    if (s_report_interval_ms < MIN_REPORT_INTERVAL_MS || s_report_interval_ms > MAX_INTERVAL_MS) {
        s_report_interval_ms = DEFAULT_REPORT_INTERVAL_MS;
    }
    if (s_heartbeat_interval_ms > MAX_INTERVAL_MS) {
        s_heartbeat_interval_ms = DEFAULT_HEARTBEAT_INTERVAL_MS;
    }
    return s_base_url[0] != '\0';
}

static bool save_configuration(const char *base_url, const char *token, uint32_t report_interval_ms,
                               uint32_t heartbeat_interval_ms) {
    nvs_handle_t handle;
    if (nvs_open(kNamespace, NVS_READWRITE, &handle) != ESP_OK) return false;
    esp_err_t result = nvs_set_str(handle, kBaseUrlKey, base_url);
    // 空 Token 表示“不改”，保留原有值。
    if (result == ESP_OK && token != NULL && token[0] != '\0') {
        result = nvs_set_str(handle, kTokenKey, token);
    }
    if (result == ESP_OK) result = nvs_set_u32(handle, kReportIntervalKey, report_interval_ms);
    if (result == ESP_OK) result = nvs_set_u32(handle, kHeartbeatIntervalKey, heartbeat_interval_ms);
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    if (result != ESP_OK) return false;

    snprintf(s_base_url, sizeof(s_base_url), "%s", base_url);
    if (token != NULL && token[0] != '\0') snprintf(s_token, sizeof(s_token), "%s", token);
    s_report_interval_ms = report_interval_ms;
    s_heartbeat_interval_ms = heartbeat_interval_ms;
    return true;
}

/** 拼接设备 ID：芯片 MAC 低 48 位。 */
static void build_device_id(void) {
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(s_device_id, sizeof(s_device_id), "esp32s3-%02X%02X%02X%02X%02X%02X", mac[0], mac[1],
             mac[2], mac[3], mac[4], mac[5]);
}

void reporter_begin(void) {
    build_device_id();
    load_configuration();
    s_last_heartbeat_ms = app_millis();
    s_heartbeat_attempted = s_heartbeat_interval_ms > 0;
    slog_printf("[REPORT] device_id=%s configured=%s report=%lus heartbeat=%lus", s_device_id,
                s_base_url[0] != '\0' ? "yes" : "no",
                (unsigned long)(s_report_interval_ms / 1000),
                (unsigned long)(s_heartbeat_interval_ms / 1000));
}

void reporter_set_link_up(bool up) { s_link_up = up; }

const char *reporter_device_id(void) { return s_device_id; }

ReportUploadStatus reporter_status(void) {
    ReportUploadStatus result = {
        .has_data_upload = s_has_data_upload,
        .last_data_upload_ms = s_last_data_upload_ms,
        .has_heartbeat_upload = s_has_heartbeat_upload,
        .last_heartbeat_upload_ms = s_last_heartbeat_upload_ms,
    };
    if (s_base_url[0] == '\0') {
        result.api_connectivity = API_NOT_CONFIGURED;
    } else if (s_last_http_code == 0) {
        result.api_connectivity = API_PENDING;
    } else if (s_last_http_code > 0) {
        result.api_connectivity = API_REACHABLE;
    } else {
        result.api_connectivity = API_UNREACHABLE;
    }
    return result;
}

/** 生成请求体：只包含当前有效的传感器字段。 */
static void build_body(const SensorData *data, sbuf *body) {
    char number[32];
    sbuf_append(body, "{\"device_id\":");
    sbuf_append_json_string(body, s_device_id);
    json_number(number, sizeof(number), data->light1Percent, 1);
    sbuf_appendf(body, ",\"light1\":%s", number);
    json_number(number, sizeof(number), data->light2Percent, 1);
    sbuf_appendf(body, ",\"light2\":%s", number);
    sbuf_appendf(body, ",\"light1_adc\":%u", data->light1Raw);
    sbuf_appendf(body, ",\"light2_adc\":%u", data->light2Raw);
    if (data->mq135WarmedUp && !isnan(data->mq135AqiEstimate)) {
        json_number(number, sizeof(number), data->mq135AqiEstimate, 0);
        sbuf_appendf(body, ",\"aqi\":%s", number);
    }
    if (data->thValid && !isnan(data->temperatureC)) {
        json_number(number, sizeof(number), data->temperatureC, 1);
        sbuf_appendf(body, ",\"temperature\":%s", number);
    }
    if (data->pressureValid && isfinite(data->pressureHpa)) {
        json_number(number, sizeof(number), data->pressureHpa, 1);
        sbuf_appendf(body, ",\"pressure\":%s", number);
    }
    if (data->thValid && isfinite(data->humidityPercent) && data->humidityPercent >= 0.0f &&
        data->humidityPercent <= 100.0f) {
        json_number(number, sizeof(number), data->humidityPercent, 1);
        sbuf_appendf(body, ",\"humidity\":%s", number);
    }
    sbuf_appendf(body, ",\"presence\":%s", data->presenceDetected ? "true" : "false");

    char timestamp[32];
    rtc_iso_string(timestamp, sizeof(timestamp));
    if (timestamp[0] != '\0') {
        sbuf_append(body, ",\"timestamp\":");
        sbuf_append_json_string(body, timestamp);
    }
    sbuf_append(body, "}");
}

static int map_transport_error(esp_err_t error) {
    switch (error) {
        case ESP_ERR_HTTP_CONNECT:
        case ESP_ERR_HTTP_CONNECTING:
        case ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME:
        case ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT:
        case ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST:
            return TRANSPORT_CONNECTION_FAILED;
        case ESP_ERR_HTTP_WRITE_DATA:
            return TRANSPORT_WRITE_FAILED;
        case ESP_ERR_HTTP_FETCH_HEADER:
        case ESP_ERR_HTTP_INVALID_TRANSPORT:
            return TRANSPORT_INVALID_RESPONSE;
        case ESP_ERR_HTTP_READ_TIMEOUT:
        case ESP_ERR_HTTP_INCOMPLETE_DATA:
            return TRANSPORT_READ_TIMEOUT;
        default:
            return TRANSPORT_CONNECTION_FAILED;
    }
}

/** 执行一次 HTTP(S) 上报，返回 HTTP 状态码或负数传输错误码。 */
static int upload(const SensorData *data, const char *kind) {
    ParsedUrl url;
    if (!parse_http_url(s_base_url, &url)) {
        s_last_http_code = TRANSPORT_INVALID_RESPONSE;
        append_log(kind, s_last_http_code, "invalid API Base URL", 0);
        return s_last_http_code;
    }

    sbuf body;
    sbuf_init(&body);
    build_body(data, &body);

    // 8(scheme) + 140(Host) + 256(path) + 结尾，留足余量避免截断。
    char full_url[512];
    snprintf(full_url, sizeof(full_url), "%s://%s%s", url.secure ? "https" : "http",
             url.host_header, url.path);

    esp_http_client_config_t config = {
        .url = full_url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = IO_TIMEOUT_MS,
        .buffer_size = 512,
        .buffer_size_tx = 512,
        .disable_auto_redirect = true,
        .crt_bundle_attach = url.secure ? esp_crt_bundle_attach : NULL,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        sbuf_free(&body);
        s_last_http_code = TRANSPORT_CONNECTION_FAILED;
        append_log(kind, s_last_http_code, "client init failed", 0);
        return s_last_http_code;
    }

    esp_http_client_set_header(client, "Content-Type", "application/json; charset=utf-8");
    if (s_token[0] != '\0') {
        char authorization[MAX_TOKEN_LENGTH + 24];
        snprintf(authorization, sizeof(authorization), "Bearer %s", s_token);
        esp_http_client_set_header(client, "Authorization", authorization);
    }
    esp_http_client_set_post_field(client, sbuf_str(&body), (int)body.len);

    const esp_err_t result = esp_http_client_perform(client);
    char response[MAX_LOG_RESPONSE_LENGTH + 1] = {0};
    int code = 0;
    if (result == ESP_OK) {
        code = esp_http_client_get_status_code(client);
        const int read = esp_http_client_read_response(client, response, sizeof(response) - 1);
        if (read > 0) {
            response[read] = '\0';
        } else {
            response[0] = '\0';
        }
    } else {
        code = map_transport_error(result);
        snprintf(response, sizeof(response), "%s", esp_err_to_name(result));
    }
    esp_http_client_cleanup(client);

    s_last_http_code = code;
    append_log(kind, code, response, body.len);
    if (code == 201) {
        slog_printf("[REPORT] %s HTTP 201 uploaded bytes=%u", kind, (unsigned)body.len);
    } else if (code > 0) {
        slog_printf("[REPORT] %s failed: HTTP %d", kind, code);
    } else {
        slog_printf("[REPORT] %s transport failed: code=%d error=%s", kind, code, response);
    }
    sbuf_free(&body);
    return code;
}

/** HTTPS 之前必须有可信的系统时间，否则无法校验证书有效期。 */
static bool ensure_tls_time(void) {
    if (!strncasecmp(s_base_url, "http://", 7)) return true;  // 纯 HTTP 无所谓
    if (rtc_ntp_pending()) return false;
    if (rtc_is_valid()) {
        if (s_time_sync_started && !s_time_sync_complete_logged) {
            slog_write("[REPORT] TLS clock synchronized");
            s_time_sync_complete_logged = true;
        }
        return true;
    }

    if (!s_time_sync_started) {
        rtc_update_ntp(s_link_up);
        s_time_sync_started = true;
        s_time_sync_started_ms = app_millis();
        slog_write("[REPORT] waiting for SNTP time before HTTPS certificate verification");
    }
    if (!s_time_sync_failure_logged &&
        app_millis() - s_time_sync_started_ms >= TIME_SYNC_WARNING_MS) {
        s_last_http_code = TRANSPORT_TIME_UNAVAILABLE;
        append_log("tls", s_last_http_code, "waiting for network time; HTTPS request deferred", 0);
        slog_write("[REPORT] SNTP time unavailable; HTTPS remains deferred and will retry");
        s_time_sync_failure_logged = true;
    }
    return false;
}

void reporter_update(const SensorData *data) {
    if (data == NULL) return;
    if (s_base_url[0] == '\0' || !s_link_up) return;
    if ((int32_t)(app_millis() - s_upload_not_before_ms) < 0) return;
    if (!ensure_tls_time()) return;

    const uint32_t now = app_millis();
    const bool heartbeat_due =
        s_heartbeat_interval_ms > 0 &&
        (!s_heartbeat_attempted || now - s_last_heartbeat_ms >= s_heartbeat_interval_ms);
    const bool report_due = !s_report_attempted || now - s_last_report_ms >= s_report_interval_ms;

    // 手动触发优先：占用一次数据上报配额，若心跳同时到期就一并算完。
    if (s_manual_requested) {
        s_manual_requested = false;
        s_last_data_upload_ms = now;
        s_has_data_upload = true;
        upload(data, "manual");
        s_last_report_ms = now;
        s_report_attempted = true;
        if (heartbeat_due) {
            s_last_heartbeat_ms = now;
            s_last_heartbeat_upload_ms = now;
            s_heartbeat_attempted = true;
            s_has_heartbeat_upload = true;
        }
        return;
    }

    // 心跳同样携带完整数据；两种周期同时到期时一条请求即可满足。
    if (heartbeat_due) {
        s_last_data_upload_ms = now;
        s_last_heartbeat_upload_ms = now;
        s_has_data_upload = true;
        s_has_heartbeat_upload = true;
        upload(data, "heartbeat");
        s_last_report_ms = now;
        s_last_heartbeat_ms = now;
        s_report_attempted = true;
        s_heartbeat_attempted = true;
        return;
    }

    if (report_due) {
        s_last_data_upload_ms = now;
        s_has_data_upload = true;
        upload(data, "report");
        s_last_report_ms = now;
        s_report_attempted = true;
    }
}

// ---------------------------------------------------------------------------
// WebUI 路由
// ---------------------------------------------------------------------------

static esp_err_t send_json(httpd_req_t *request, const char *status, sbuf *body) {
    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    const esp_err_t result = httpd_resp_send(request, sbuf_str(body), body->len);
    sbuf_free(body);
    return result;
}

static void append_api_connectivity(sbuf *out, ApiConnectivity connectivity) {
    const char *text = "pending";
    if (connectivity == API_NOT_CONFIGURED) {
        text = "not_configured";
    } else if (connectivity == API_REACHABLE) {
        text = "reachable";
    } else if (connectivity == API_UNREACHABLE) {
        text = "unreachable";
    }
    sbuf_appendf(out, "\"%s\"", text);
}

static esp_err_t handle_configuration_get(httpd_req_t *request) {
    const ReportUploadStatus status = reporter_status();
    sbuf out;
    sbuf_init(&out);
    sbuf_append(&out, "{\"deviceId\":");
    sbuf_append_json_string(&out, s_device_id);
    sbuf_append(&out, ",\"baseUrl\":");
    sbuf_append_json_string(&out, s_base_url);
    sbuf_appendf(&out, ",\"tokenConfigured\":%s", s_token[0] != '\0' ? "true" : "false");
    sbuf_appendf(&out, ",\"configured\":%s", s_base_url[0] != '\0' ? "true" : "false");
    sbuf_appendf(&out, ",\"reportIntervalSec\":%u", (unsigned)(s_report_interval_ms / 1000));
    sbuf_appendf(&out, ",\"heartbeatIntervalSec\":%u", (unsigned)(s_heartbeat_interval_ms / 1000));
    sbuf_appendf(&out, ",\"secure\":%s", !strncasecmp(s_base_url, "https://", 8) ? "true" : "false");
    sbuf_appendf(&out, ",\"tlsTimeReady\":%s", rtc_is_valid() ? "true" : "false");
    sbuf_appendf(&out, ",\"wifiConnected\":%s", s_link_up ? "true" : "false");
    sbuf_appendf(&out, ",\"uptimeMs\":%u", (unsigned)app_millis());
    sbuf_appendf(&out, ",\"hasDataUpload\":%s", status.has_data_upload ? "true" : "false");
    sbuf_appendf(&out, ",\"lastDataUploadMs\":%u", (unsigned)status.last_data_upload_ms);
    sbuf_appendf(&out, ",\"hasHeartbeatUpload\":%s", status.has_heartbeat_upload ? "true" : "false");
    sbuf_appendf(&out, ",\"lastHeartbeatUploadMs\":%u", (unsigned)status.last_heartbeat_upload_ms);
    sbuf_append(&out, ",\"apiConnectivity\":");
    append_api_connectivity(&out, status.api_connectivity);
    sbuf_appendf(&out, ",\"lastHttpCode\":%d}", s_last_http_code);
    return send_json(request, "200 OK", &out);
}

static esp_err_t handle_configuration_post(httpd_req_t *request) {
    char body[512];
    if (!http_form_read_body(request, body, sizeof(body), NULL)) {
        sbuf out;
        sbuf_init(&out);
        sbuf_append(&out, "{\"ok\":false,\"error\":\"invalid reporting configuration\"}");
        return send_json(request, "400 Bad Request", &out);
    }

    char base_url[MAX_BASE_URL_LENGTH + 1] = {0};
    char token[MAX_TOKEN_LENGTH + 1] = {0};
    char report_text[16] = {0};
    char heartbeat_text[16] = {0};
    http_form_get(body, "base_url", base_url, sizeof(base_url));
    http_form_get(body, "token", token, sizeof(token));
    http_form_get(body, "report_interval", report_text, sizeof(report_text));
    http_form_get(body, "heartbeat_interval", heartbeat_text, sizeof(heartbeat_text));

    const size_t length = strlen(base_url);
    while (length > 0 && base_url[length - 1] == '/') base_url[length - 1] = '\0';

    uint32_t report_interval = s_report_interval_ms;
    uint32_t heartbeat_interval = s_heartbeat_interval_ms;
    const bool report_valid =
        report_text[0] == '\0' || parse_interval_seconds(report_text, 1, &report_interval);
    const bool heartbeat_valid = heartbeat_text[0] == '\0' || strcmp(heartbeat_text, "0") == 0 ||
                                 parse_interval_seconds(heartbeat_text, 1, &heartbeat_interval);
    if (strcmp(heartbeat_text, "0") == 0) heartbeat_interval = 0;

    sbuf out;
    sbuf_init(&out);
    if (!valid_base_url(base_url) || !valid_token(token) || !report_valid || !heartbeat_valid) {
        sbuf_append(&out, "{\"ok\":false,\"error\":\"invalid reporting configuration\"}");
        return send_json(request, "400 Bad Request", &out);
    }
    if (!save_configuration(base_url, token, report_interval, heartbeat_interval)) {
        sbuf_append(&out, "{\"ok\":false,\"error\":\"configuration save failed\"}");
        return send_json(request, "500 Internal Server Error", &out);
    }

    s_report_attempted = false;
    // 先让本次 HTTP 响应返回，再触发可能阻塞的上传。
    s_upload_not_before_ms = app_millis() + 1000;
    s_last_heartbeat_ms = app_millis();
    s_heartbeat_attempted = s_heartbeat_interval_ms > 0;
    s_last_http_code = 0;
    s_time_sync_failure_logged = false;
    slog_printf("[REPORT] configuration saved: base_url=%s token=%s report=%lus heartbeat=%lus",
                s_base_url, s_token[0] != '\0' ? "configured" : "missing",
                (unsigned long)(s_report_interval_ms / 1000),
                (unsigned long)(s_heartbeat_interval_ms / 1000));
    sbuf_append(&out, "{\"ok\":true}");
    return send_json(request, "200 OK", &out);
}

static esp_err_t handle_manual_report(httpd_req_t *request) {
    sbuf out;
    sbuf_init(&out);
    if (s_base_url[0] == '\0') {
        sbuf_append(&out, "{\"ok\":false,\"error\":\"reporting is not configured\"}");
        return send_json(request, "400 Bad Request", &out);
    }
    if (!s_link_up) {
        sbuf_append(&out, "{\"ok\":false,\"error\":\"Wi-Fi is not connected\"}");
        return send_json(request, "409 Conflict", &out);
    }
    s_manual_requested = true;
    s_upload_not_before_ms = app_millis() + 300;
    sbuf_append(&out, "{\"ok\":true,\"queued\":true}");
    return send_json(request, "200 OK", &out);
}

static esp_err_t handle_logs_get(httpd_req_t *request) {
    sbuf out;
    sbuf_init(&out);
    sbuf_append(&out, "[");
    for (uint8_t i = 0; i < s_log_count; ++i) {
        const LogEntry *entry = &s_logs[i];
        if (i != 0) sbuf_append(&out, ",");
        sbuf_appendf(&out, "{\"timeMs\":%u,\"kind\":", (unsigned)entry->time_ms);
        sbuf_append_json_string(&out, entry->kind);
        sbuf_appendf(&out, ",\"code\":%d,\"requestBytes\":%u,\"response\":", entry->code,
                     (unsigned)entry->request_bytes);
        sbuf_append_json_string(&out, entry->response);
        sbuf_append(&out, "}");
    }
    sbuf_append(&out, "]");
    return send_json(request, "200 OK", &out);
}

static esp_err_t handle_logs_clear(httpd_req_t *request) {
    s_log_count = 0;
    sbuf out;
    sbuf_init(&out);
    sbuf_append(&out, "{\"ok\":true}");
    return send_json(request, "200 OK", &out);
}

void reporter_register_routes(httpd_handle_t server) {
    s_server = server;
    const httpd_uri_t routes[] = {
        {.uri = "/api/reporting", .method = HTTP_GET, .handler = handle_configuration_get},
        {.uri = "/api/reporting", .method = HTTP_POST, .handler = handle_configuration_post},
        {.uri = "/api/reporting/send", .method = HTTP_POST, .handler = handle_manual_report},
        {.uri = "/api/reporting/logs", .method = HTTP_GET, .handler = handle_logs_get},
        {.uri = "/api/reporting/logs/clear", .method = HTTP_POST, .handler = handle_logs_clear},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        const esp_err_t result = httpd_register_uri_handler(server, &routes[i]);
        if (result != ESP_OK) {
            ESP_LOGE(kTag, "route %s registration failed: %s", routes[i].uri,
                     esp_err_to_name(result));
        }
    }
}
