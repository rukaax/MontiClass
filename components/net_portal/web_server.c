#include <math.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>

#include "actuator_command.h"
#include "app_util.h"
#include "cJSON.h"
#include "gts_root_r1_cross_pem.h"
#include "buzzer.h"
#include "config_store.h"
#include "env_control.h"
#include "esp_app_desc.h"
#include "esp_image_format.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "fan.h"
#include "http_form.h"
#include "lighting.h"
#include "net_portal.h"
#include "oled.h"
#include "portal_internal.h"
#include "reporter.h"
#include "rtc_clock.h"
#include "sensors.h"
#include "servo.h"
#include "system_log.h"
#include "thresholds.h"

// 由 CMake 的 EMBED_FILES 嵌入的静态页面（与 Arduino 版拼装结果逐字节一致）。
extern const uint8_t index_html_start[] asm("_binary_index_html_start");
extern const uint8_t index_html_end[] asm("_binary_index_html_end");
extern const uint8_t settings_html_start[] asm("_binary_settings_html_start");
extern const uint8_t settings_html_end[] asm("_binary_settings_html_end");
extern const uint8_t network_html_start[] asm("_binary_network_html_start");
extern const uint8_t network_html_end[] asm("_binary_network_html_end");
extern const uint8_t system_html_start[] asm("_binary_system_html_start");
extern const uint8_t system_html_end[] asm("_binary_system_html_end");

static const char *kTag = "WEB";

static esp_err_t send_json(httpd_req_t *request, const char *status, sbuf *body) {
    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    const esp_err_t result = httpd_resp_send(request, sbuf_str(body), (ssize_t)body->len);
    sbuf_free(body);
    return result;
}

static esp_err_t send_html_text(httpd_req_t *request, const char *status, const char *html) {
    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    return httpd_resp_sendstr(request, html);
}

static esp_err_t send_page(httpd_req_t *request, const uint8_t *start, const uint8_t *end) {
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    return httpd_resp_send(request, (const char *)start, end - start);
}

static bool read_body(httpd_req_t *request, char *buffer, size_t buffer_size) {
    return http_form_read_body(request, buffer, buffer_size, NULL);
}

// ---------------------------------------------------------------------------
// 页面
// ---------------------------------------------------------------------------

static esp_err_t index_handler(httpd_req_t *request) {
    return send_page(request, index_html_start, index_html_end);
}

static esp_err_t settings_page_handler(httpd_req_t *request) {
    return send_page(request, settings_html_start, settings_html_end);
}

static esp_err_t network_page_handler(httpd_req_t *request) {
    return send_page(request, network_html_start, network_html_end);
}

static esp_err_t system_page_handler(httpd_req_t *request) {
    return send_page(request, system_html_start, system_html_end);
}

// 系统探测地址也回到入口页，让手机的“登录网络”提示直接进入 WebUI。
static esp_err_t redirect_to_root(httpd_req_t *request) {
    httpd_resp_set_status(request, "302 Found");
    httpd_resp_set_hdr(request, "Location", "/");
    return httpd_resp_send(request, NULL, 0);
}

static esp_err_t redirect_not_found(httpd_req_t *request, httpd_err_code_t error) {
    (void)error;
    return redirect_to_root(request);
}

// ---------------------------------------------------------------------------
// /api/status
// ---------------------------------------------------------------------------

static esp_err_t status_handler(httpd_req_t *request) {
    SensorData data;
    sensors_snapshot(&data);
    char timestamp[32];
    rtc_iso_string(timestamp, sizeof(timestamp));
    char ip[20];
    portal_station_ip(ip, sizeof(ip));
    char number[24];

    sbuf out;
    sbuf_init(&out);
    json_number(number, sizeof(number), data.light1Percent, 0);
    sbuf_appendf(&out, "{\"light\":%s", number);
    json_number(number, sizeof(number), data.light2Percent, 0);
    sbuf_appendf(&out, ",\"light2\":%s", number);
    if (data.mq135WarmedUp) {
        json_number(number, sizeof(number), data.mq135AqiEstimate, 0);
        sbuf_appendf(&out, ",\"air\":%s", number);
    } else {
        sbuf_append(&out, ",\"air\":null");
    }
    sbuf_appendf(&out, ",\"airRaw\":%u,\"airMv\":%u,\"airBaseline\":%u,\"airReady\":%s",
                 data.mq135Raw, data.mq135MilliVolts, data.mq135BaselineRaw,
                 data.mq135WarmedUp ? "true" : "false");
    sbuf_append(&out, ",\"temperature\":");
    if (data.thValid && isfinite(data.temperatureC)) {
        json_number(number, sizeof(number), data.temperatureC, 1);
        sbuf_append(&out, number);
    } else {
        sbuf_append(&out, "null");
    }
    sbuf_append(&out, ",\"humidity\":");
    if (data.thValid && isfinite(data.humidityPercent)) {
        json_number(number, sizeof(number), data.humidityPercent, 0);
        sbuf_append(&out, number);
    } else {
        sbuf_append(&out, "null");
    }
    sbuf_append(&out, ",\"pressure\":");
    if (data.pressureValid && isfinite(data.pressureHpa)) {
        json_number(number, sizeof(number), data.pressureHpa, 1);
        sbuf_append(&out, number);
    } else {
        sbuf_append(&out, "null");
    }
    sbuf_appendf(&out, ",\"presence\":%s", data.presenceDetected ? "true" : "false");
    sbuf_appendf(&out, ",\"provisioning\":%s", portal_is_provisioning() ? "true" : "false");
    sbuf_appendf(&out, ",\"connected\":%s", portal_station_connected() ? "true" : "false");
    sbuf_appendf(&out, ",\"rtcNow\":\"%s\",\"rtcValid\":%s", timestamp,
                 timestamp[0] != '\0' ? "true" : "false");
    sbuf_append(&out, ",\"ntpServer\":");
    sbuf_append_json_string(&out, rtc_ntp_server());
    sbuf_append(&out, ",\"apSsid\":");
    sbuf_append_json_string(&out, portal_ap_ssid());
    sbuf_append(&out, ",\"ip\":");
    if (portal_is_provisioning()) {
        sbuf_append_json_string(&out, "192.168.4.1");
    } else {
        sbuf_append_json_string(&out, ip);
    }
    sbuf_append(&out, "}");
    return send_json(request, "200 OK", &out);
}

// ---------------------------------------------------------------------------
// /api/lighting-config
// ---------------------------------------------------------------------------

static esp_err_t lighting_config_get(httpd_req_t *request) {
    Thresholds thresholds;
    config_store_get_thresholds(&thresholds);
    SensorData data;
    sensors_snapshot(&data);
    char start[6];
    char end[6];
    format_time_of_day(thresholds.lightingStartMinute, start, sizeof(start));
    format_time_of_day(thresholds.lightingEndMinute, end, sizeof(end));
    const bool rtc_valid = rtc_is_valid();

    sbuf out;
    sbuf_init(&out);
    sbuf_appendf(&out, "{\"light1\":%.0f,\"light2\":%.0f,\"threshold\":%.0f,\"hold\":%.0f",
                 (double)data.light1Percent, (double)data.light2Percent,
                 (double)thresholds.outdoorLightThresholdPercent,
                 (double)thresholds.lightHoldPercent);
    sbuf_appendf(&out, ",\"start\":\"%s\",\"end\":\"%s\"", start, end);
    sbuf_appendf(&out, ",\"fanTimeout\":%u,\"lightingTimeout\":%u",
                 (unsigned)thresholds.fanNoPresenceTimeoutSeconds,
                 (unsigned)thresholds.lightingNoPresenceTimeoutSeconds);
    sbuf_appendf(&out, ",\"automatic\":%s", lighting_manual_mode() ? "false" : "true");
    sbuf_appendf(&out, ",\"rtcValid\":%s", rtc_valid ? "true" : "false");
    sbuf_appendf(&out, ",\"scheduleActive\":%s",
                 env_schedule_active(&thresholds) ? "true" : "false");
    sbuf_appendf(&out, ",\"outdoorDark\":%s", env_outdoor_dark() ? "true" : "false");
    sbuf_appendf(&out, ",\"presenceRecent\":%s}", env_lighting_presence_recent() ? "true" : "false");
    return send_json(request, "200 OK", &out);
}

static esp_err_t lighting_config_post(httpd_req_t *request) {
    char body[512];
    if (!read_body(request, body, sizeof(body))) {
        sbuf out;
        sbuf_init(&out);
        sbuf_append(&out, "{\"ok\":false,\"message\":\"自动控制设置不完整\"}");
        return send_json(request, "400 Bad Request", &out);
    }

    char threshold_text[16];
    char hold_text[16];
    char start_text[16];
    char end_text[16];
    char fan_text[16];
    char lighting_text[16];
    if (!http_form_get(body, "threshold", threshold_text, sizeof(threshold_text)) ||
        !http_form_get(body, "hold", hold_text, sizeof(hold_text)) ||
        !http_form_get(body, "start", start_text, sizeof(start_text)) ||
        !http_form_get(body, "end", end_text, sizeof(end_text)) ||
        !http_form_get(body, "fan_timeout", fan_text, sizeof(fan_text)) ||
        !http_form_get(body, "lighting_timeout", lighting_text, sizeof(lighting_text))) {
        sbuf out;
        sbuf_init(&out);
        sbuf_append(&out, "{\"ok\":false,\"message\":\"自动控制设置不完整\"}");
        return send_json(request, "400 Bad Request", &out);
    }

    const int threshold = atoi(threshold_text);
    const int hold = atoi(hold_text);
    const long fan_timeout = atol(fan_text);
    const long lighting_timeout = atol(lighting_text);
    uint16_t start = 0;
    uint16_t end = 0;

    const char *error = NULL;
    if (threshold < 0 || threshold > 100) {
        error = "室外光照阈值必须在0到100之间";
    } else if (hold < 0 || hold > 100) {
        error = "光照保持率必须在0到100之间";
    } else if (fan_timeout < 1 || fan_timeout > 86400) {
        error = "无人关风扇延时必须在1到86400秒之间";
    } else if (lighting_timeout < 1 || lighting_timeout > 86400) {
        error = "无人关灯延时必须在1到86400秒之间";
    } else if (!parse_time_of_day(start_text, &start) || !parse_time_of_day(end_text, &end)) {
        error = "时间必须使用24小时制 HH:MM";
    }

    sbuf out;
    sbuf_init(&out);
    if (error != NULL) {
        sbuf_append(&out, "{\"ok\":false,\"message\":");
        sbuf_append_json_string(&out, error);
        sbuf_append(&out, "}");
        return send_json(request, "400 Bad Request", &out);
    }

    Thresholds next;
    config_store_get_thresholds(&next);
    next.outdoorLightThresholdPercent = (float)threshold;
    next.lightHoldPercent = (float)hold;
    next.lightingStartMinute = start;
    next.lightingEndMinute = end;
    next.fanNoPresenceTimeoutSeconds = (uint32_t)fan_timeout;
    next.lightingNoPresenceTimeoutSeconds = (uint32_t)lighting_timeout;
    if (!config_store_apply_thresholds(&next)) {
        sbuf_append(&out, "{\"ok\":false,\"message\":\"自动控制设置保存失败\"}");
        return send_json(request, "500 Internal Server Error", &out);
    }
    sbuf_append(&out, "{\"ok\":true,\"message\":\"自动控制设置已保存\"}");
    return send_json(request, "200 OK", &out);
}

// ---------------------------------------------------------------------------
// /api/thresholds
// ---------------------------------------------------------------------------

static esp_err_t thresholds_get(httpd_req_t *request) {
    Thresholds thresholds;
    config_store_get_thresholds(&thresholds);
    char start[6];
    char end[6];
    format_time_of_day(thresholds.lightingStartMinute, start, sizeof(start));
    format_time_of_day(thresholds.lightingEndMinute, end, sizeof(end));

    sbuf out;
    sbuf_init(&out);
    sbuf_appendf(&out, "{\"outdoor\":%.0f,\"hold\":%.0f,\"aqi\":%.0f,\"temperature\":%.1f",
                 (double)thresholds.outdoorLightThresholdPercent,
                 (double)thresholds.lightHoldPercent, (double)thresholds.mq135Aqi,
                 (double)thresholds.temperatureC);
    sbuf_appendf(&out, ",\"humidity\":%.0f", (double)thresholds.humidityPercent);
    sbuf_appendf(&out, ",\"fanTimeout\":%u,\"lightingTimeout\":%u",
                 (unsigned)thresholds.fanNoPresenceTimeoutSeconds,
                 (unsigned)thresholds.lightingNoPresenceTimeoutSeconds);
    sbuf_appendf(&out, ",\"start\":\"%s\",\"end\":\"%s\"}", start, end);
    return send_json(request, "200 OK", &out);
}

static esp_err_t thresholds_post(httpd_req_t *request) {
    char body[512];
    if (!read_body(request, body, sizeof(body))) {
        sbuf out;
        sbuf_init(&out);
        sbuf_append(&out, "{\"ok\":false,\"message\":\"阈值参数不完整\"}");
        return send_json(request, "400 Bad Request", &out);
    }

    static const char *required[] = {"outdoor", "hold",        "aqi",     "temperature",
                                     "humidity", "fan_timeout", "lighting_timeout", "start", "end"};
    char values[9][16];
    for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); ++i) {
        if (!http_form_get(body, required[i], values[i], sizeof(values[i]))) {
            sbuf out;
            sbuf_init(&out);
            sbuf_append(&out, "{\"ok\":false,\"message\":\"阈值参数不完整\"}");
            return send_json(request, "400 Bad Request", &out);
        }
    }

    const float outdoor = strtof(values[0], NULL);
    const float hold = strtof(values[1], NULL);
    const float aqi = strtof(values[2], NULL);
    const float temperature = strtof(values[3], NULL);
    const float humidity = strtof(values[4], NULL);
    const long fan_timeout = atol(values[5]);
    const long lighting_timeout = atol(values[6]);
    uint16_t start = 0;
    uint16_t end = 0;
    const bool valid = isfinite(outdoor) && isfinite(hold) && isfinite(aqi) &&
                       isfinite(temperature) && isfinite(humidity) && outdoor >= 0 &&
                       outdoor <= 100 && hold >= 0 && hold <= 100 && aqi >= 0 && aqi <= 500 &&
                       temperature >= 0 && temperature <= 60 && humidity >= 0 && humidity <= 100 &&
                       fan_timeout >= 1 && fan_timeout <= 86400 && lighting_timeout >= 1 &&
                       lighting_timeout <= 86400 &&
                       parse_time_of_day(values[7], &start) && parse_time_of_day(values[8], &end);

    sbuf out;
    sbuf_init(&out);
    if (!valid) {
        sbuf_append(&out, "{\"ok\":false,\"message\":\"阈值超出允许范围\"}");
        return send_json(request, "400 Bad Request", &out);
    }

    Thresholds next;
    config_store_get_thresholds(&next);
    next.outdoorLightThresholdPercent = outdoor;
    next.lightHoldPercent = hold;
    next.mq135Aqi = aqi;
    next.temperatureC = temperature;
    next.humidityPercent = humidity;
    next.fanNoPresenceTimeoutSeconds = (uint32_t)fan_timeout;
    next.lightingNoPresenceTimeoutSeconds = (uint32_t)lighting_timeout;
    next.lightingStartMinute = start;
    next.lightingEndMinute = end;
    if (!config_store_apply_thresholds(&next)) {
        sbuf_append(&out, "{\"ok\":false,\"message\":\"阈值保存失败\"}");
        return send_json(request, "500 Internal Server Error", &out);
    }
    sbuf_append(&out, "{\"ok\":true,\"message\":\"全部阈值已保存\"}");
    return send_json(request, "200 OK", &out);
}

// ---------------------------------------------------------------------------
// /api/time
// ---------------------------------------------------------------------------

static esp_err_t time_get(httpd_req_t *request) {
    char now[32];
    rtc_iso_string(now, sizeof(now));
    char date[11] = "";
    char clock[9] = "";
    if (strlen(now) >= 19) {
        memcpy(date, now, 10);
        date[10] = '\0';
        memcpy(clock, now + 11, 8);
        clock[8] = '\0';
    }

    sbuf out;
    sbuf_init(&out);
    sbuf_append(&out, "{\"now\":");
    sbuf_append_json_string(&out, now);
    sbuf_append(&out, ",\"date\":");
    sbuf_append_json_string(&out, date);
    sbuf_append(&out, ",\"time\":");
    sbuf_append_json_string(&out, clock);
    sbuf_appendf(&out, ",\"valid\":%s", now[0] != '\0' ? "true" : "false");
    sbuf_append(&out, ",\"ntpServer\":");
    sbuf_append_json_string(&out, rtc_ntp_server());
    sbuf_appendf(&out, ",\"ntpPending\":%s}", rtc_ntp_pending() ? "true" : "false");
    return send_json(request, "200 OK", &out);
}

static esp_err_t time_post(httpd_req_t *request) {
    char body[512];
    if (!read_body(request, body, sizeof(body))) {
        sbuf out;
        sbuf_init(&out);
        sbuf_append(&out, "{\"ok\":false,\"message\":\"请求正文无效\"}");
        return send_json(request, "400 Bad Request", &out);
    }

    sbuf out;
    sbuf_init(&out);

    char ntp_server[132];
    if (http_form_get(body, "ntp_server", ntp_server, sizeof(ntp_server)) &&
        ntp_server[0] != '\0') {
        if (!rtc_set_ntp_server(ntp_server)) {
            sbuf_append(&out, "{\"ok\":false,\"message\":\"NTP 服务器格式或保存失败\"}");
            return send_json(request, "400 Bad Request", &out);
        }
    }

    char datetime[40] = {0};
    char date[16];
    char clock[16];
    if (http_form_get(body, "date", date, sizeof(date)) &&
        http_form_get(body, "time", clock, sizeof(clock))) {
        snprintf(datetime, sizeof(datetime), "%sT%s", date, clock);
    }

    char sync_text[8] = {0};
    http_form_get(body, "sync", sync_text, sizeof(sync_text));
    const bool sync_requested = strcmp(sync_text, "1") == 0;

    bool manual_set = false;
    if (datetime[0] != '\0') {
        unsigned year = 0;
        unsigned month = 0;
        unsigned day = 0;
        unsigned hour = 0;
        unsigned minute = 0;
        unsigned second = 0;
        const int parsed =
            sscanf(datetime, "%u-%u-%uT%u:%u:%u", &year, &month, &day, &hour, &minute, &second);
        if (parsed < 5 || parsed > 6 || year > 65535 || month > 255 || day > 255 || hour > 255 ||
            minute > 255 || second > 255) {
            sbuf_append(&out, "{\"ok\":false,\"message\":\"时间格式错误\"}");
            return send_json(request, "400 Bad Request", &out);
        }
        RtcDateTime value = {
            .year = (uint16_t)year,
            .month = (uint8_t)month,
            .day = (uint8_t)day,
            .hour = (uint8_t)hour,
            .minute = (uint8_t)minute,
            .second = (uint8_t)(parsed == 6 ? second : 0),
        };
        manual_set = rtc_set(&value);
        if (!manual_set) {
            sbuf_append(&out, "{\"ok\":false,\"message\":\"RTC 写入失败或日期无效\"}");
            return send_json(request, "400 Bad Request", &out);
        }
    }

    if (sync_requested) {
        if (!portal_station_connected()) {
            sbuf_append(&out,
                        "{\"ok\":false,\"message\":\"NTP 配置已保存，Wi-Fi 联网后自动校时\"}");
            return send_json(request, "409 Conflict", &out);
        }
        rtc_request_ntp_sync();
    }

    const char *message = manual_set ? "手动校时完成"
                                     : (sync_requested ? "NTP 校时请求已发送" : "NTP 配置已保存");
    sbuf_append(&out, "{\"ok\":true,\"message\":");
    sbuf_append_json_string(&out, message);
    sbuf_append(&out, "}");
    return send_json(request, "200 OK", &out);
}

// ---------------------------------------------------------------------------
// /api/networks、/api/wifi
// ---------------------------------------------------------------------------

static esp_err_t networks_handler(httpd_req_t *request) {
    // start=1 只由按钮发出；后续轮询不再误触发新扫描。
    size_t query_length = httpd_req_get_url_query_len(request) + 1;
    if (query_length > 1) {
        char query[64];
        if (query_length <= sizeof(query) &&
            httpd_req_get_url_query_str(request, query, query_length) == ESP_OK) {
            char value[8];
            if (httpd_query_key_value(query, "start", value, sizeof(value)) == ESP_OK &&
                strcmp(value, "1") == 0) {
                portal_start_scan();
            }
        }
    }
    sbuf out;
    sbuf_init(&out);
    portal_scan_json(&out);
    return send_json(request, "200 OK", &out);
}

static esp_err_t wifi_post(httpd_req_t *request) {
    char body[256];
    if (!read_body(request, body, sizeof(body))) {
        return send_html_text(request, "400 Bad Request",
                              "<p>Wi-Fi 名称或密码格式不正确。</p><a href='/'>返回</a>");
    }
    char ssid[65];
    char password[80];
    http_form_get(body, "ssid", ssid, sizeof(ssid));
    http_form_get(body, "password", password, sizeof(password));

    const size_t ssid_length = strlen(ssid);
    const size_t password_length = strlen(password);
    if (ssid_length == 0 || ssid_length > 32 || password_length > 63 ||
        (password_length > 0 && password_length < 8)) {
        return send_html_text(request, "400 Bad Request",
                              "<p>Wi-Fi 名称或密码格式不正确。</p><a href='/'>返回</a>");
    }
    if (!portal_apply_wifi_credentials(ssid, password)) {
        return send_html_text(request, "500 Internal Server Error",
                              "<p>保存 Wi-Fi 失败，请重试。</p>");
    }
    return send_html_text(request, "200 OK",
                          "<p>已保存，设备正在连接 Wi-Fi。热点会关闭。</p>");
}

static esp_err_t wifi_reset_post(httpd_req_t *request) {
    portal_clear_credentials_and_reprovision();
    return send_html_text(request, "200 OK",
                          "<p>已清除 Wi-Fi。热点正在重新开启，请稍候。</p>");
}

// ---------------------------------------------------------------------------
// /api/actuator
// ---------------------------------------------------------------------------

static esp_err_t actuator_get(httpd_req_t *request) {
    sbuf out;
    sbuf_init(&out);
    sbuf_appendf(&out, "{\"ready\":%s,\"angle\":%u,\"manual\":%s", servo_ready() ? "true" : "false",
                 servo_current_angle(), servo_manual_mode() ? "true" : "false");
    sbuf_appendf(&out, ",\"fanReady\":%s,\"fanRunning\":%s,\"fanManual\":%s",
                 fan_ready() ? "true" : "false", fan_running() ? "true" : "false",
                 fan_manual_mode() ? "true" : "false");
    sbuf_appendf(&out, ",\"fanDirection\":%d,\"fanSpeed\":%u,\"fanRpm\":%u,\"fanTach\":%lu,"
                 "\"fanDuty\":%u",
                 (int)fan_direction(), fan_speed_percent(), (unsigned)fan_rpm(),
                 (unsigned long)fan_tach_edges(), (unsigned)fan_duty_ticks());
    sbuf_appendf(&out, ",\"lightingReady\":%s,\"lightingManual\":%s",
                 lighting_ready() ? "true" : "false", lighting_manual_mode() ? "true" : "false");
    sbuf_appendf(&out, ",\"led1Brightness\":%u,\"led2Brightness\":%u,\"led3Brightness\":%u",
                 lighting_brightness_percent(1), lighting_brightness_percent(2),
                 lighting_brightness_percent(3));
    sbuf_appendf(&out, ",\"buzzerEnabled\":%s}", buzzer_enabled() ? "true" : "false");
    return send_json(request, "200 OK", &out);
}

static esp_err_t actuator_post(httpd_req_t *request) {
    char body[512];
    if (!read_body(request, body, sizeof(body))) {
        sbuf out;
        sbuf_init(&out);
        sbuf_append(&out, "{\"ok\":false,\"message\":\"请求正文无效\"}");
        return send_json(request, "400 Bad Request", &out);
    }
    const char *status = "400 Bad Request";
    sbuf json;
    sbuf_init(&json);
    actuator_command_handle(body, &status, &json);
    return send_json(request, status, &json);
}

// ---------------------------------------------------------------------------
// /api/system-log、/api/system-info
// ---------------------------------------------------------------------------

static esp_err_t system_log_get(httpd_req_t *request) {
    sbuf out;
    sbuf_init(&out);
    slog_json(&out);
    return send_json(request, "200 OK", &out);
}

static esp_err_t system_log_clear(httpd_req_t *request) {
    slog_clear();
    sbuf out;
    sbuf_init(&out);
    sbuf_append(&out, "{\"ok\":true}");
    return send_json(request, "200 OK", &out);
}

static esp_err_t system_info_handler(httpd_req_t *request) {
    uint32_t flash_size = 0;
    esp_flash_get_physical_size(NULL, &flash_size);
    const esp_partition_t *running = esp_ota_get_running_partition();
    // 通过镜像头读取实际占用的 Flash 字节数（等价于 Arduino 的 ESP.getSketchSize()）。
    uint32_t app_bytes = 0;
    if (running != NULL) {
        esp_partition_pos_t position = {.offset = running->address, .size = running->size};
        esp_image_metadata_t metadata = {0};
        if (esp_image_verify(ESP_IMAGE_VERIFY, &position, &metadata) == ESP_OK) {
            app_bytes = metadata.image_len;
        }
    }

    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);

    const uint32_t heap_total = heap_caps_get_total_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const uint32_t heap_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const bool psram_found = esp_psram_is_initialized();
    const uint32_t psram_bytes = psram_found ? esp_psram_get_size() : 0;
    const uint32_t psram_free = psram_found ? heap_caps_get_free_size(MALLOC_CAP_SPIRAM) : 0;

    sbuf out;
    sbuf_init(&out);
    // 本固件不使用动态调频，直接取编译期配置的主频。
    sbuf_appendf(&out, "{\"chip\":\"%s\",\"cpuMHz\":%u", CONFIG_IDF_TARGET,
                 (unsigned)CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
    sbuf_appendf(&out, ",\"cpuId\":\"%02X%02X%02X%02X%02X%02X\"", mac[0], mac[1], mac[2], mac[3],
                 mac[4], mac[5]);
    sbuf_appendf(&out, ",\"flashBytes\":%u", (unsigned)flash_size);
    sbuf_appendf(&out, ",\"appBytes\":%u", (unsigned)app_bytes);
    sbuf_appendf(&out, ",\"appPartitionBytes\":%u", (unsigned)(running != NULL ? running->size : 0));
    sbuf_appendf(&out, ",\"heapBytes\":%u,\"heapFree\":%u,\"heapUsed\":%u", (unsigned)heap_total,
                 (unsigned)heap_free, (unsigned)(heap_total >= heap_free ? heap_total - heap_free : 0));
    sbuf_appendf(&out, ",\"psramFound\":%s", psram_found ? "true" : "false");
    sbuf_appendf(&out, ",\"psramBytes\":%u,\"psramFree\":%u,\"psramUsed\":%u", (unsigned)psram_bytes,
                 (unsigned)psram_free, (unsigned)(psram_bytes >= psram_free ? psram_bytes - psram_free : 0));
    sbuf_append(&out, ",\"temperature\":null,\"oledI2c\":");
    oled_i2c_devices_json(&out);
    sbuf_append(&out, ",\"rtcI2c\":");
    rtc_i2c_devices_json(&out);
    sbuf_append(&out, "}");
    return send_json(request, "200 OK", &out);
}


// ---------------------------------------------------------------------------
// AI 决策：本地 WebUI 触发，ESP32 把当前数据 POST 给平台，平台调用大模型后
// 返回一组执行器设置。设备端直接应用，因此这个入口本身就是“AI 决策模式”。
// ---------------------------------------------------------------------------

static esp_err_t send_cjson(httpd_req_t *request, const char *status, cJSON *root) {
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (body == NULL) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    const esp_err_t result = httpd_resp_send(request, body, (ssize_t)strlen(body));
    cJSON_free(body);
    return result;
}

static esp_err_t ai_decision_error(httpd_req_t *request, const char *status, const char *message) {
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
    cJSON_AddBoolToObject(root, "ok", false);
    cJSON_AddStringToObject(root, "message", message);
    return send_cjson(request, status, root);
}

static esp_err_t ai_decision_post(httpd_req_t *request) {
    SensorData data;
    sensors_snapshot(&data);

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) return ai_decision_error(request, "500 Internal Server Error", "内存不足");
    cJSON *state = cJSON_AddObjectToObject(root, "state");
    if (state == NULL) {
        cJSON_Delete(root);
        return ai_decision_error(request, "500 Internal Server Error", "内存不足");
    }
    if (data.thValid && isfinite(data.temperatureC)) cJSON_AddNumberToObject(state, "temperature", data.temperatureC);
    if (data.thValid && isfinite(data.humidityPercent)) cJSON_AddNumberToObject(state, "humidity", data.humidityPercent);
    if (data.mq135WarmedUp && isfinite(data.mq135AqiEstimate)) cJSON_AddNumberToObject(state, "aqi", data.mq135AqiEstimate);
    if (data.pressureValid && isfinite(data.pressureHpa)) cJSON_AddNumberToObject(state, "pressure", data.pressureHpa);
    cJSON_AddNumberToObject(state, "light1", data.light1Percent);
    cJSON_AddNumberToObject(state, "light2", data.light2Percent);
    cJSON_AddBoolToObject(state, "presence", data.presenceDetected);
    cJSON_AddNumberToObject(state, "fan_rpm", fan_rpm());
    // AI 决策需要知道当前时间：白天/傍晚/夜间和上课时段的策略不同。
    char time_iso[40];
    rtc_iso_string(time_iso, sizeof(time_iso));
    if (time_iso[0] != '\0') cJSON_AddStringToObject(state, "time", time_iso);
    const time_t now_epoch = time(NULL);
    if (now_epoch > 1700000000) cJSON_AddNumberToObject(state, "timestamp", (double)now_epoch);

    cJSON *actuator = cJSON_AddObjectToObject(state, "actuator");
    if (actuator == NULL) return ai_decision_error(request, "500 Internal Server Error", "内存不足");
    cJSON_AddNumberToObject(actuator, "led1", lighting_brightness_percent(1));
    cJSON_AddNumberToObject(actuator, "led2", lighting_brightness_percent(2));
    cJSON_AddNumberToObject(actuator, "led3", lighting_brightness_percent(3));
    cJSON_AddNumberToObject(actuator, "fan_percent", fan_speed_percent());
    cJSON_AddNumberToObject(actuator, "servo_angle", servo_current_angle());
    cJSON_AddBoolToObject(actuator, "buzzer", buzzer_enabled());

    char *payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (payload == NULL) return ai_decision_error(request, "500 Internal Server Error", "内存不足");

    MqttStatus mqtt = reporter_status();
    char host[sizeof(mqtt.broker)];
    snprintf(host, sizeof(host), "%s", mqtt.broker);
    char *slash = strchr(host, '/');
    if (slash != NULL) *slash = '\0';
    if (host[0] == '\0') {
        cJSON_free(payload);
        return ai_decision_error(request, "503 Service Unavailable", "MQTT 未配置，无法定位平台地址");
    }
    const char *password = reporter_device_password();
    if (password == NULL || password[0] == '\0') {
        cJSON_free(payload);
        return ai_decision_error(request, "503 Service Unavailable", "设备密钥未配置");
    }

    char url[192];
    snprintf(url, sizeof(url), "https://%s/api/device/ai-decision", host);
    esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 25000,
        .cert_pem = gts_root_r1_cross_pem,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        cJSON_free(payload);
        return ai_decision_error(request, "500 Internal Server Error", "HTTP 客户端初始化失败");
    }
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "X-Device-ID", reporter_device_id());
    esp_http_client_set_header(client, "X-Device-Key", password);
    esp_http_client_set_post_field(client, payload, (int)strlen(payload));

    esp_err_t err = esp_http_client_perform(client);
    const int status = esp_http_client_get_status_code(client);
    char *response = NULL;
    if (err == ESP_OK && status == 200) {
        response = calloc(1, 8192);
        if (response != NULL) {
            const int read = esp_http_client_read_response(client, response, 8191);
            if (read < 0) response[0] = '\0';
        }
    }
    esp_http_client_cleanup(client);
    cJSON_free(payload);

    if (response == NULL) {
        return ai_decision_error(request, "502 Bad Gateway", "AI 服务请求失败");
    }
    cJSON *parsed = cJSON_Parse(response);
    free(response);
    if (parsed == NULL) return ai_decision_error(request, "502 Bad Gateway", "AI 返回格式错误");
    cJSON *data_obj = cJSON_GetObjectItem(parsed, "data");
    cJSON *act = data_obj ? cJSON_GetObjectItem(data_obj, "actuator") : NULL;
    if (act == NULL) {
        cJSON *msg = data_obj ? cJSON_GetObjectItem(data_obj, "message") : NULL;
        const char *text = cJSON_IsString(msg) ? msg->valuestring : "AI 未返回执行器配置";
        cJSON_Delete(parsed);
        return ai_decision_error(request, "502 Bad Gateway", text);
    }
    cJSON *l1 = cJSON_GetObjectItem(act, "led1");
    cJSON *l2 = cJSON_GetObjectItem(act, "led2");
    cJSON *l3 = cJSON_GetObjectItem(act, "led3");
    cJSON *fan = cJSON_GetObjectItem(act, "fan_percent");
    cJSON *angle = cJSON_GetObjectItem(act, "servo_angle");
    cJSON *buzzer = cJSON_GetObjectItem(act, "buzzer");
    if (!cJSON_IsNumber(l1) || !cJSON_IsNumber(l2) || !cJSON_IsNumber(l3) ||
        !cJSON_IsNumber(fan) || !cJSON_IsNumber(angle) || !cJSON_IsBool(buzzer)) {
        cJSON_Delete(parsed);
        return ai_decision_error(request, "502 Bad Gateway", "AI 返回字段不完整");
    }

    const bool applied = lighting_set_manual((uint8_t)l1->valueint, (uint8_t)l2->valueint,
                                              (uint8_t)l3->valueint) &&
                         fan_set_manual(1, (uint8_t)fan->valueint) &&
                         servo_set_manual_angle((uint16_t)angle->valueint) &&
                         buzzer_set_enabled(cJSON_IsTrue(buzzer));
    cJSON *reason = data_obj ? cJSON_GetObjectItem(data_obj, "reason") : NULL;
    cJSON *out = cJSON_CreateObject();
    cJSON_AddBoolToObject(out, "ok", applied);
    cJSON_AddStringToObject(out, "reason", cJSON_IsString(reason) ? reason->valuestring : "");
    cJSON_AddNumberToObject(out, "led1", lighting_brightness_percent(1));
    cJSON_AddNumberToObject(out, "led2", lighting_brightness_percent(2));
    cJSON_AddNumberToObject(out, "led3", lighting_brightness_percent(3));
    cJSON_AddNumberToObject(out, "fan_percent", fan_speed_percent());
    cJSON_AddNumberToObject(out, "servo_angle", servo_current_angle());
    cJSON_AddBoolToObject(out, "buzzer", buzzer_enabled());
    cJSON_Delete(parsed);
    if (!applied) {
        cJSON_Delete(out);
        return ai_decision_error(request, "502 Bad Gateway", "执行器应用失败");
    }
    return send_cjson(request, "200 OK", out);
}

// ---------------------------------------------------------------------------
// 路由注册
// ---------------------------------------------------------------------------

void web_register_routes(httpd_handle_t server) {
    const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = index_handler},

        {.uri = "/network", .method = HTTP_GET, .handler = network_page_handler},
        {.uri = "/settings", .method = HTTP_GET, .handler = settings_page_handler},
        {.uri = "/auto", .method = HTTP_GET, .handler = settings_page_handler},
        {.uri = "/thresholds", .method = HTTP_GET, .handler = settings_page_handler},
        {.uri = "/actuators", .method = HTTP_GET, .handler = settings_page_handler},
        {.uri = "/system", .method = HTTP_GET, .handler = system_page_handler},
        {.uri = "/api/status", .method = HTTP_GET, .handler = status_handler},
        {.uri = "/api/lighting-config", .method = HTTP_GET, .handler = lighting_config_get},
        {.uri = "/api/lighting-config", .method = HTTP_POST, .handler = lighting_config_post},
        {.uri = "/api/thresholds", .method = HTTP_GET, .handler = thresholds_get},
        {.uri = "/api/thresholds", .method = HTTP_POST, .handler = thresholds_post},
        {.uri = "/api/time", .method = HTTP_GET, .handler = time_get},
        {.uri = "/api/time", .method = HTTP_POST, .handler = time_post},
        {.uri = "/api/networks", .method = HTTP_GET, .handler = networks_handler},
        {.uri = "/api/wifi", .method = HTTP_POST, .handler = wifi_post},
        {.uri = "/api/wifi/reset", .method = HTTP_POST, .handler = wifi_reset_post},
        {.uri = "/api/actuator", .method = HTTP_GET, .handler = actuator_get},
        {.uri = "/api/actuator", .method = HTTP_POST, .handler = actuator_post},
        {.uri = "/api/ai-decision", .method = HTTP_POST, .handler = ai_decision_post},
        {.uri = "/api/system-log", .method = HTTP_GET, .handler = system_log_get},
        {.uri = "/api/system-log/clear", .method = HTTP_POST, .handler = system_log_clear},
        {.uri = "/api/system-info", .method = HTTP_GET, .handler = system_info_handler},
        {.uri = "/generate_204", .method = HTTP_GET, .handler = redirect_to_root},
        {.uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = redirect_to_root},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        const esp_err_t result = httpd_register_uri_handler(server, &routes[i]);
        if (result != ESP_OK) {
            ESP_LOGE(kTag, "route %s registration failed: %s", routes[i].uri,
                     esp_err_to_name(result));
        }
    }
}

// ---------------------------------------------------------------------------
// 服务器生命周期
// ---------------------------------------------------------------------------

static httpd_handle_t s_http_server = NULL;

esp_err_t web_server_start(void) {
    if (s_http_server != NULL) return ESP_OK;

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    // 页面、API 与上报路由合计约 28 条，预留足够空间。
    config.max_uri_handlers = 40;
    config.lru_purge_enable = true;
    config.stack_size = 8192;
    if (httpd_start(&s_http_server, &config) != ESP_OK) {
        ESP_LOGE(kTag, "httpd start failed");
        s_http_server = NULL;
        return ESP_FAIL;
    }

    web_register_routes(s_http_server);
    reporter_register_routes(s_http_server);
    // 未匹配的路径（含各类系统探测地址）统一跳回入口页。
    httpd_register_err_handler(s_http_server, HTTPD_404_NOT_FOUND, redirect_not_found);
    ESP_LOGI(kTag, "web portal ready on port 80");
    return ESP_OK;
}
