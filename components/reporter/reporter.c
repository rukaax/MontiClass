#include "reporter.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ai_mode.h"
#include "app_util.h"
#include "buzzer.h"
#include "cJSON.h"
#include "config_store.h"
#include "gts_root_r1_cross_pem.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "mqtt_client.h"  // IDF 6 / espressif-mqtt 1.x 的公开头文件
#include "fan.h"
#include "http_form.h"
#include "lighting.h"
#include "nvs.h"
#include "rtc_clock.h"
#include "servo.h"
#include "system_log.h"

static const char *kTag = "MQTT";

#define MAX_HOST_LENGTH MQTT_MAX_HOST_LENGTH
#define MAX_PASSWORD_LENGTH 64
#define MIN_REPORT_INTERVAL_S 1U
#define MAX_REPORT_INTERVAL_S 3600U
#define MAX_ACTUATOR_CACHE 384
#define FORM_BUFFER 512

static const char *kNamespace = "mqtt_cfg";
static const char *kHostKey = "host";
static const char *kPortKey = "port";
static const char *kPassKey = "pass";
static const char *kIntervalKey = "interval_s";

static char s_device_id[32];
static char s_host[MAX_HOST_LENGTH + 1];
static char s_hostname[128];
static char s_path[128];
static char s_password[MAX_PASSWORD_LENGTH + 1];
static uint16_t s_port = MQTT_DEFAULT_PORT;
static uint32_t s_interval_s = MQTT_DEFAULT_REPORT_SECONDS;

static char s_topic_report[MQTT_MAX_TOPIC_LENGTH];
static char s_topic_actuator[MQTT_MAX_TOPIC_LENGTH];
static char s_topic_online[MQTT_MAX_TOPIC_LENGTH];
static char s_topic_cmd[MQTT_MAX_TOPIC_LENGTH];
static char s_topic_ack[MQTT_MAX_TOPIC_LENGTH];

static esp_mqtt_client_handle_t s_client = NULL;
static bool s_started = false;
static bool s_online = false;
static volatile bool s_link_up = false;

static bool s_has_publish = false;
static uint32_t s_last_publish_ms = 0;
static uint32_t s_publish_count = 0;
static uint32_t s_last_report_ms = 0;

static char s_last_actuator[MAX_ACTUATOR_CACHE];
static SensorData s_last_data;
static bool s_has_data = false;

// ---------------------------------------------------------------------------
// 工具
// ---------------------------------------------------------------------------

static uint8_t clamp_percent(float value) {
    if (!isfinite(value)) return 0;
    if (value < 0.0f) return 0;
    if (value > 100.0f) return 100;
    return (uint8_t)(value + 0.5f);
}

static uint16_t clamp_angle(float value) {
    if (!isfinite(value)) return 0;
    if (value < 0.0f) return 0;
    if (value > 180.0f) return 180;
    return (uint16_t)(value + 0.5f);
}

/** "18:30" -> 1110；非法返回 false。 */
static bool parse_hhmm(const char *text, uint16_t *minute_of_day) {
    if (text == NULL || minute_of_day == NULL) return false;
    int hour = 0;
    int minute = 0;
    if (sscanf(text, "%d:%d", &hour, &minute) != 2) return false;
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) return false;
    *minute_of_day = (uint16_t)(hour * 60 + minute);
    return true;
}

static void build_topics(void) {
    snprintf(s_topic_report, sizeof(s_topic_report), MQTT_TOPIC_PREFIX "/%s/report", s_device_id);
    snprintf(s_topic_actuator, sizeof(s_topic_actuator), MQTT_TOPIC_PREFIX "/%s/actuator",
             s_device_id);
    snprintf(s_topic_online, sizeof(s_topic_online), MQTT_TOPIC_PREFIX "/%s/online", s_device_id);
    snprintf(s_topic_cmd, sizeof(s_topic_cmd), MQTT_TOPIC_PREFIX "/%s/cmd", s_device_id);
    snprintf(s_topic_ack, sizeof(s_topic_ack), MQTT_TOPIC_PREFIX "/%s/cmd_ack", s_device_id);
}

// ---------------------------------------------------------------------------
// 配置（NVS）
// ---------------------------------------------------------------------------

static void load_config(void) {
    s_host[0] = '\0';
    s_password[0] = '\0';
    s_port = MQTT_DEFAULT_PORT;
    s_interval_s = MQTT_DEFAULT_REPORT_SECONDS;

    nvs_handle_t handle;
    if (nvs_open(kNamespace, NVS_READONLY, &handle) != ESP_OK) return;
    size_t length = sizeof(s_host);
    nvs_get_str(handle, kHostKey, s_host, &length);
    length = sizeof(s_password);
    nvs_get_str(handle, kPassKey, s_password, &length);
    uint32_t value = 0;
    if (nvs_get_u32(handle, kPortKey, &value) == ESP_OK && value > 0 && value <= 65535) {
        s_port = (uint16_t)value;
    }
    if (nvs_get_u32(handle, kIntervalKey, &value) == ESP_OK) {
        if (value < MIN_REPORT_INTERVAL_S) value = MIN_REPORT_INTERVAL_S;
        if (value > MAX_REPORT_INTERVAL_S) value = MAX_REPORT_INTERVAL_S;
        s_interval_s = value;
    }
    nvs_close(handle);
}

static bool save_config(const char *host, uint16_t port, const char *password,
                        uint32_t interval_s) {
    nvs_handle_t handle;
    if (nvs_open(kNamespace, NVS_READWRITE, &handle) != ESP_OK) return false;
    const bool ok = nvs_set_str(handle, kHostKey, host) == ESP_OK &&
                    nvs_set_u32(handle, kPortKey, port) == ESP_OK &&
                    nvs_set_str(handle, kPassKey, password) == ESP_OK &&
                    nvs_set_u32(handle, kIntervalKey, interval_s) == ESP_OK &&
                    nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    return ok;
}

// ---------------------------------------------------------------------------
// 发布
// ---------------------------------------------------------------------------

static bool publish(const char *topic, char *json) {
    if (json == NULL) return false;
    if (!s_online || s_client == NULL) {
        cJSON_free(json);
        return false;
    }
    const int message_id = esp_mqtt_client_publish(s_client, topic, json, 0, 1, 0);
    cJSON_free(json);
    if (message_id < 0) return false;
    s_has_publish = true;
    s_last_publish_ms = app_millis();
    ++s_publish_count;
    return true;
}

/** 按指定小数位写入数值：cJSON 默认会把 float 打成 17 位有效数字。 */
static void add_number(cJSON *root, const char *key, double value, unsigned decimals) {
    const double factor = pow(10.0, (double)decimals);
    cJSON_AddNumberToObject(root, key, round(value * factor) / factor);
}

static void add_timestamp(cJSON *root) {
    char timestamp[32];
    rtc_iso_string(timestamp, sizeof(timestamp));
    if (timestamp[0] != '\0') cJSON_AddStringToObject(root, "ts", timestamp);
}

static void publish_report(const SensorData *data) {
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) return;
    cJSON_AddStringToObject(root, "device_id", s_device_id);
    add_timestamp(root);

    // 字段与平台文档 4.1 一致：百分比/温度/湿度/气压保留 1 位小数，AQI 与 ADC 为整数。
    add_number(root, "light1", data->light1Percent, 1);
    add_number(root, "light2", data->light2Percent, 1);
    cJSON_AddNumberToObject(root, "light1_adc", data->light1Raw);
    cJSON_AddNumberToObject(root, "light2_adc", data->light2Raw);
    if (data->mq135WarmedUp && !isnan(data->mq135AqiEstimate)) {
        add_number(root, "aqi", data->mq135AqiEstimate, 0);
    }
    if (data->thValid && isfinite(data->temperatureC)) {
        add_number(root, "temperature", data->temperatureC, 1);
    }
    if (data->thValid && isfinite(data->humidityPercent)) {
        add_number(root, "humidity", data->humidityPercent, 1);
    }
    if (data->pressureValid && isfinite(data->pressureHpa)) {
        add_number(root, "pressure", data->pressureHpa, 1);
    }
    cJSON_AddBoolToObject(root, "presence", data->presenceDetected);
    if (fan_ready()) cJSON_AddNumberToObject(root, "fan_rpm", fan_rpm());

    publish(s_topic_report, cJSON_PrintUnformatted(root));
    cJSON_Delete(root);
}

static void publish_actuator(void) {
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) return;
    cJSON_AddStringToObject(root, "device_id", s_device_id);
    add_timestamp(root);
    cJSON_AddNumberToObject(root, "led1", lighting_brightness_percent(0));
    cJSON_AddNumberToObject(root, "led2", lighting_brightness_percent(1));
    cJSON_AddNumberToObject(root, "led3", lighting_brightness_percent(2));
    cJSON_AddNumberToObject(root, "fan_percent", fan_speed_percent());
    cJSON_AddNumberToObject(root, "fan_rpm", fan_rpm());
    cJSON_AddNumberToObject(root, "servo_angle", servo_current_angle());
    cJSON_AddBoolToObject(root, "buzzer", buzzer_enabled());
    cJSON_AddBoolToObject(root, "manual",
                          lighting_manual_mode() || fan_manual_mode() || servo_manual_mode());
    cJSON_AddBoolToObject(root, "ai_decision", ai_mode_enabled());

    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == NULL) return;
    // 状态没变就不重复发，减少 Broker 与后端写入压力。
    if (strncmp(json, s_last_actuator, MAX_ACTUATOR_CACHE) == 0) {
        cJSON_free(json);
        return;
    }
    snprintf(s_last_actuator, sizeof(s_last_actuator), "%s", json);
    publish(s_topic_actuator, json);
}

static void publish_ack(const char *id, bool ok, const char *error) {
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) return;
    cJSON_AddStringToObject(root, "id", id == NULL ? "" : id);
    cJSON_AddBoolToObject(root, "ok", ok);
    if (!ok && error != NULL) cJSON_AddStringToObject(root, "err", error);
    add_timestamp(root);
    publish(s_topic_ack, cJSON_PrintUnformatted(root));
    cJSON_Delete(root);
}

// ---------------------------------------------------------------------------
// 指令处理
// ---------------------------------------------------------------------------

static bool apply_thresholds(cJSON *object) {
    if (object == NULL) return true;
    Thresholds thresholds;
    config_store_get_thresholds(&thresholds);

    const cJSON *item = NULL;
    if ((item = cJSON_GetObjectItem(object, "outdoor")) != NULL) {
        thresholds.outdoorLightThresholdPercent = (float)item->valuedouble;
    }
    if ((item = cJSON_GetObjectItem(object, "hold")) != NULL) {
        thresholds.lightHoldPercent = (float)item->valuedouble;
    }
    if ((item = cJSON_GetObjectItem(object, "aqi")) != NULL) {
        thresholds.mq135Aqi = (float)item->valuedouble;
    }
    if ((item = cJSON_GetObjectItem(object, "temperature")) != NULL) {
        thresholds.temperatureC = (float)item->valuedouble;
    }
    if ((item = cJSON_GetObjectItem(object, "humidity")) != NULL) {
        thresholds.humidityPercent = (float)item->valuedouble;
    }
    if ((item = cJSON_GetObjectItem(object, "fan_timeout")) != NULL) {
        thresholds.fanNoPresenceTimeoutSeconds = (uint32_t)item->valuedouble;
    }
    if ((item = cJSON_GetObjectItem(object, "light_timeout")) != NULL) {
        thresholds.lightingNoPresenceTimeoutSeconds = (uint32_t)item->valuedouble;
    }
    uint16_t minute = 0;
    if ((item = cJSON_GetObjectItem(object, "start")) != NULL && cJSON_IsString(item) &&
        parse_hhmm(item->valuestring, &minute)) {
        thresholds.lightingStartMinute = minute;
    }
    if ((item = cJSON_GetObjectItem(object, "end")) != NULL && cJSON_IsString(item) &&
        parse_hhmm(item->valuestring, &minute)) {
        thresholds.lightingEndMinute = minute;
    }
    return config_store_apply_thresholds(&thresholds);
}

static void handle_command(const char *payload, size_t length) {
    cJSON *root = cJSON_ParseWithLength(payload, length);
    if (root == NULL) {
        slog_write("[MQTT] cmd: invalid JSON, ignored");
        return;
    }

    const cJSON *id_item = cJSON_GetObjectItem(root, "id");
    const char *id = cJSON_IsString(id_item) ? id_item->valuestring : "";
    bool ok = true;
    const char *error = NULL;

    // 云端模式：auto / manual / ai，或单路 servo_auto / fan_auto / lighting_auto。
    const cJSON *mode_item = cJSON_GetObjectItem(root, "mode");
    if (cJSON_IsString(mode_item)) {
        const char *mode = mode_item->valuestring;
        if (strcmp(mode, "auto") == 0) {
            servo_resume_automatic();
            fan_resume_automatic();
            lighting_resume_automatic();
            ai_mode_set_enabled(false);
        } else if (strcmp(mode, "manual") == 0) {
            ai_mode_set_enabled(false);
            if (servo_ready()) servo_set_manual_angle(servo_current_angle());
            if (fan_ready()) fan_set_manual(fan_direction(), fan_speed_percent());
            if (lighting_ready()) {
                lighting_set_manual(lighting_brightness_percent(1), lighting_brightness_percent(2),
                                    lighting_brightness_percent(3));
            }
        } else if (strcmp(mode, "ai") == 0) {
            ai_mode_set_enabled(true);
            ai_mode_request_run();
        } else if (strcmp(mode, "servo_auto") == 0) {
            servo_resume_automatic();
            ai_mode_set_enabled(false);
        } else if (strcmp(mode, "fan_auto") == 0) {
            fan_resume_automatic();
            ai_mode_set_enabled(false);
        } else if (strcmp(mode, "lighting_auto") == 0) {
            lighting_resume_automatic();
            ai_mode_set_enabled(false);
        } else if (strcmp(mode, "servo_manual") == 0) {
            if (servo_ready()) servo_set_manual_angle(servo_current_angle());
            ai_mode_set_enabled(false);
        } else if (strcmp(mode, "fan_manual") == 0) {
            if (fan_ready()) fan_set_manual(fan_direction(), fan_speed_percent());
            ai_mode_set_enabled(false);
        } else if (strcmp(mode, "lighting_manual") == 0) {
            if (lighting_ready()) {
                lighting_set_manual(lighting_brightness_percent(1), lighting_brightness_percent(2),
                                    lighting_brightness_percent(3));
            }
            ai_mode_set_enabled(false);
        } else {
            ok = false;
            error = "unknown mode";
        }
    }

    // 只要云端携带执行器数值，整体切换为手动；未给出的通道保持当前值。
    const bool has_actuator = cJSON_GetObjectItem(root, "led1") != NULL ||
                              cJSON_GetObjectItem(root, "led2") != NULL ||
                              cJSON_GetObjectItem(root, "led3") != NULL ||
                              cJSON_GetObjectItem(root, "fan_percent") != NULL ||
                              cJSON_GetObjectItem(root, "servo_angle") != NULL ||
                              cJSON_GetObjectItem(root, "buzzer") != NULL;
    if (has_actuator) {
        ai_mode_set_enabled(false);
        if (servo_ready()) servo_set_manual_angle(servo_current_angle());
        if (fan_ready()) fan_set_manual(fan_direction(), fan_speed_percent());
        if (lighting_ready()) {
            lighting_set_manual(lighting_brightness_percent(1), lighting_brightness_percent(2),
                                lighting_brightness_percent(3));
        }
    }

    // 灯光：带任意一路即整体进入手动模式，未给出的通道保持当前值。
    const cJSON *led1 = cJSON_GetObjectItem(root, "led1");
    const cJSON *led2 = cJSON_GetObjectItem(root, "led2");
    const cJSON *led3 = cJSON_GetObjectItem(root, "led3");
    if (led1 != NULL || led2 != NULL || led3 != NULL) {
        const uint8_t l1 = led1 != NULL ? clamp_percent((float)led1->valuedouble)
                                        : lighting_brightness_percent(0);
        const uint8_t l2 = led2 != NULL ? clamp_percent((float)led2->valuedouble)
                                        : lighting_brightness_percent(1);
        const uint8_t l3 = led3 != NULL ? clamp_percent((float)led3->valuedouble)
                                        : lighting_brightness_percent(2);
        if (!lighting_set_manual(l1, l2, l3)) {
            ok = false;
            error = "lighting not ready";
        }
    }

    const cJSON *fan = cJSON_GetObjectItem(root, "fan_percent");
    if (fan != NULL && !fan_set_manual(1, clamp_percent((float)fan->valuedouble))) {
        ok = false;
        error = "fan not ready";
    }

    const cJSON *angle = cJSON_GetObjectItem(root, "servo_angle");
    if (angle != NULL && !servo_set_manual_angle(clamp_angle((float)angle->valuedouble))) {
        ok = false;
        error = "servo not ready";
    }

    const cJSON *buzzer = cJSON_GetObjectItem(root, "buzzer");
    if (buzzer != NULL && !buzzer_set_enabled(cJSON_IsTrue(buzzer))) {
        ok = false;
        error = "buzzer save failed";
    }

    cJSON *thresholds = cJSON_GetObjectItem(root, "thresholds");
    if (thresholds != NULL && !apply_thresholds(thresholds)) {
        ok = false;
        error = "thresholds save failed";
    }

    publish_ack(id, ok, error);
    publish_actuator();
    slog_printf("[MQTT] cmd id=%s ok=%d%s%s", id, ok ? 1 : 0, error ? " err=" : "",
                error ? error : "");
    cJSON_Delete(root);
}

// ---------------------------------------------------------------------------
// MQTT 客户端
// ---------------------------------------------------------------------------

static void mqtt_event_handler(void *arg, esp_event_base_t base, int32_t event_id, void *data) {
    (void)arg;
    (void)base;
    esp_mqtt_event_handle_t event = (esp_mqtt_event_handle_t)data;
    switch ((esp_mqtt_event_id_t)event_id) {
        case MQTT_EVENT_CONNECTED:
            s_online = true;
            esp_mqtt_client_publish(s_client, s_topic_online, "1", 1, 1, 1);
            esp_mqtt_client_subscribe(s_client, s_topic_cmd, 1);
            slog_printf("[MQTT] connected %s:%u as %s; report topic %s", s_host, s_port,
                        s_device_id, s_topic_report);
            break;
        case MQTT_EVENT_DISCONNECTED:
            s_online = false;
            slog_write("[MQTT] disconnected");
            break;
        case MQTT_EVENT_DATA:
            if (event->topic_len == (int)strlen(s_topic_cmd) &&
                strncmp(event->topic, s_topic_cmd, (size_t)event->topic_len) == 0) {
                handle_command(event->data, (size_t)event->data_len);
            }
            break;
        case MQTT_EVENT_ERROR:
            if (event->error_handle != NULL) {
                ESP_LOGW(kTag, "transport error type=%d", event->error_handle->error_type);
            }
            break;
        default:
            break;
    }
}

static void start_client(void) {
    if (s_started || s_host[0] == '\0') return;

    // broker 字段兼容三种写法：
    //   1) 纯域名 + 端口：monticlass.rukaax.top + 1883
    //   2) 域名 + 路径：monticlass.rukaax.top/mqtt + 443（按端口推断 WSS）
    //   3) 完整 URI：wss://monticlass.rukaax.top/mqtt
    const char *src = s_host;
    esp_mqtt_transport_t transport = MQTT_TRANSPORT_OVER_TCP;
    uint32_t port = s_port;
    const char *path = NULL;

    if (strncmp(src, "wss://", 6) == 0) {
        transport = MQTT_TRANSPORT_OVER_WSS;
        src += 6;
    } else if (strncmp(src, "ws://", 5) == 0) {
        transport = MQTT_TRANSPORT_OVER_WS;
        src += 5;
    } else if (strncmp(src, "mqtts://", 8) == 0) {
        transport = MQTT_TRANSPORT_OVER_SSL;
        src += 8;
    } else if (strncmp(src, "ssl://", 6) == 0) {
        transport = MQTT_TRANSPORT_OVER_SSL;
        src += 6;
    } else if (strncmp(src, "mqtt://", 7) == 0) {
        src += 7;
    } else if (strncmp(src, "tcp://", 6) == 0) {
        src += 6;
    }

    const char *slash = strchr(src, '/');
    size_t host_len = slash ? (size_t)(slash - src) : strlen(src);
    if (host_len >= sizeof(s_hostname)) {
        host_len = sizeof(s_hostname) - 1;
    }
    memcpy(s_hostname, src, host_len);
    s_hostname[host_len] = '\0';

    if (slash != NULL) {
        snprintf(s_path, sizeof(s_path), "%s", slash);
        path = s_path;
    }

    // 允许 host 字段里带 :port
    char *colon = strrchr(s_hostname, ':');
    if (colon != NULL && colon[1] != '\0' &&
        strspn(colon + 1, "0123456789") == strlen(colon + 1)) {
        port = (uint32_t)atoi(colon + 1);
        *colon = '\0';
    }

    // 写了 scheme 但没改端口时，使用 scheme 的默认端口
    if (port == MQTT_DEFAULT_PORT) {
        if (transport == MQTT_TRANSPORT_OVER_WSS) {
            port = 443;
        } else if (transport == MQTT_TRANSPORT_OVER_SSL) {
            port = 8883;
        } else if (transport == MQTT_TRANSPORT_OVER_WS) {
            port = 80;
        }
    }

    // 没写 scheme 时按端口/路径推断：
    //   8883 -> 原生 MQTTS；80 + path -> ws；443 或带 path -> wss
    if (transport == MQTT_TRANSPORT_OVER_TCP) {
        if (port == 8883) {
            transport = MQTT_TRANSPORT_OVER_SSL;
        } else if (port == 80 && path != NULL) {
            transport = MQTT_TRANSPORT_OVER_WS;
        } else if (port == 443 || path != NULL) {
            transport = MQTT_TRANSPORT_OVER_WSS;
        }
    }
    if (path == NULL &&
        (transport == MQTT_TRANSPORT_OVER_WSS || transport == MQTT_TRANSPORT_OVER_WS)) {
        path = "/";
    }

    esp_mqtt_client_config_t config = {
        .broker.address.hostname = s_hostname,
        .broker.address.port = port,
        .broker.address.transport = transport,
        .broker.address.path = path,
        .broker.verification.certificate = gts_root_r1_cross_pem,
        .credentials.client_id = s_device_id,
        .credentials.username = s_device_id,
        .credentials.authentication.password = s_password[0] == '\0' ? NULL : s_password,
        .session.keepalive = 60,
        .session.last_will.topic = s_topic_online,
        .session.last_will.msg = "0",
        .session.last_will.msg_len = 1,
        .session.last_will.qos = 1,
        .session.last_will.retain = true,
        .network.reconnect_timeout_ms = 5000,
        .buffer.size = 1024,
        .buffer.out_size = 1024,
    };
    const char *transport_name = "tcp";
    if (transport == MQTT_TRANSPORT_OVER_SSL) {
        transport_name = "mqtts";
    } else if (transport == MQTT_TRANSPORT_OVER_WS) {
        transport_name = "ws";
    } else if (transport == MQTT_TRANSPORT_OVER_WSS) {
        transport_name = "wss";
    }
    slog_printf("[MQTT] connect %s:%u %s path=%s", s_hostname, (unsigned)port,
                transport_name, path == NULL ? "-" : path);

    s_client = esp_mqtt_client_init(&config);
    if (s_client == NULL) {
        slog_write("[MQTT] ERROR: client init failed");
        return;
    }
    esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, (esp_event_handler_t)mqtt_event_handler, NULL);
    if (esp_mqtt_client_start(s_client) == ESP_OK) {
        s_started = true;
    } else {
        slog_write("[MQTT] ERROR: client start failed");
        esp_mqtt_client_destroy(s_client);
        s_client = NULL;
    }
}

static void stop_client(void) {
    if (s_client == NULL) return;
    esp_mqtt_client_stop(s_client);
    esp_mqtt_client_destroy(s_client);
    s_client = NULL;
    s_started = false;
    s_online = false;
}

// ---------------------------------------------------------------------------
// 公共接口
// ---------------------------------------------------------------------------

void reporter_begin(void) {
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(s_device_id, sizeof(s_device_id), "esp32s3-%02X%02X%02X%02X%02X%02X", mac[0], mac[1],
             mac[2], mac[3], mac[4], mac[5]);
    build_topics();
    load_config();
    s_last_actuator[0] = '\0';

    if (s_host[0] == '\0') {
        slog_printf("[MQTT] not configured (device_id=%s); 在 WebUI 填写 Broker 地址", s_device_id);
    } else {
        slog_printf("[MQTT] configured broker=%s:%u interval=%us device_id=%s", s_host, s_port,
                    (unsigned)s_interval_s, s_device_id);
    }
}

void reporter_set_link_up(bool up) {
    s_link_up = up;
    if (up) {
        start_client();
    } else {
        stop_client();
    }
}

void reporter_update(const SensorData *data) {
    if (data != NULL) {
        s_last_data = *data;
        s_has_data = true;
    }
    if (!s_online) return;

    const uint32_t now = app_millis();
    const uint32_t interval_ms = s_interval_s * 1000UL;
    if (data != NULL && (s_last_report_ms == 0 || now - s_last_report_ms >= interval_ms)) {
        publish_report(data);
        s_last_report_ms = now;
    }
    publish_actuator();
}

const char *reporter_device_id(void) { return s_device_id; }
const char *reporter_device_password(void) { return s_password; }

MqttStatus reporter_status(void) {
    MqttStatus status = {0};
    status.configured = s_host[0] != '\0';
    status.online = s_online;
    status.link_up = s_link_up;
    snprintf(status.broker, sizeof(status.broker), "%s", s_host);
    status.port = s_port;
    status.report_interval_s = s_interval_s;
    status.has_publish = s_has_publish;
    status.last_publish_ms = s_last_publish_ms;
    status.publish_count = s_publish_count;
    snprintf(status.topic_report, sizeof(status.topic_report), "%s", s_topic_report);
    snprintf(status.topic_cmd, sizeof(status.topic_cmd), "%s", s_topic_cmd);
    snprintf(status.topic_ack, sizeof(status.topic_ack), "%s", s_topic_ack);
    return status;
}

// ---------------------------------------------------------------------------
// HTTP 路由：/api/mqtt
// ---------------------------------------------------------------------------

static esp_err_t mqtt_status_handler(httpd_req_t *request) {
    const MqttStatus status = reporter_status();
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
        return ESP_FAIL;
    }
    cJSON_AddStringToObject(root, "deviceId", s_device_id);
    cJSON_AddStringToObject(root, "broker", status.broker);
    cJSON_AddNumberToObject(root, "port", status.port);
    cJSON_AddNumberToObject(root, "reportIntervalSec", status.report_interval_s);
    cJSON_AddBoolToObject(root, "configured", status.configured);
    cJSON_AddBoolToObject(root, "online", status.online);
    cJSON_AddBoolToObject(root, "linkUp", status.link_up);
    cJSON_AddBoolToObject(root, "passwordConfigured", s_password[0] != '\0');
    cJSON_AddBoolToObject(root, "hasPublish", status.has_publish);
    cJSON_AddNumberToObject(root, "lastPublishMs", (double)status.last_publish_ms);
    cJSON_AddNumberToObject(root, "publishCount", (double)status.publish_count);
    cJSON_AddStringToObject(root, "topicReport", status.topic_report);
    cJSON_AddStringToObject(root, "topicCmd", status.topic_cmd);
    cJSON_AddStringToObject(root, "topicAck", status.topic_ack);
    cJSON_AddNumberToObject(root, "uptimeMs", (double)app_millis());

    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == NULL) {
        httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
        return ESP_FAIL;
    }
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    const esp_err_t result = httpd_resp_sendstr(request, json);
    cJSON_free(json);
    return result;
}

static esp_err_t mqtt_config_handler(httpd_req_t *request) {
    char body[FORM_BUFFER];
    size_t length = 0;
    if (!http_form_read_body(request, body, sizeof(body), &length)) {
        httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "body too large");
        return ESP_FAIL;
    }

    char host[MAX_HOST_LENGTH + 1] = {0};
    char port_text[8] = {0};
    char password[MAX_PASSWORD_LENGTH + 1] = {0};
    char interval_text[8] = {0};

    if (!http_form_get(body, "broker", host, sizeof(host)) || host[0] == '\0') {
        httpd_resp_set_status(request, "400 Bad Request");
        httpd_resp_set_type(request, "application/json");
        httpd_resp_sendstr(request, "{\"ok\":false,\"err\":\"broker 不能为空\"}");
        return ESP_OK;
    }
    http_form_get(body, "port", port_text, sizeof(port_text));
    http_form_get(body, "password", password, sizeof(password));
    http_form_get(body, "report_interval", interval_text, sizeof(interval_text));

    uint16_t port = MQTT_DEFAULT_PORT;
    if (port_text[0] != '\0') {
        const int parsed = atoi(port_text);
        if (parsed > 0 && parsed <= 65535) port = (uint16_t)parsed;
    }
    uint32_t interval = s_interval_s;
    if (interval_text[0] != '\0') {
        const int parsed = atoi(interval_text);
        if (parsed >= (int)MIN_REPORT_INTERVAL_S && parsed <= (int)MAX_REPORT_INTERVAL_S) {
            interval = (uint32_t)parsed;
        }
    }
    // 密码留空表示沿用已保存的密钥
    const char *next_password = password[0] == '\0' ? s_password : password;

    const bool saved = save_config(host, port, next_password, interval);
    if (!saved) {
        httpd_resp_set_status(request, "500 Internal Server Error");
        httpd_resp_set_type(request, "application/json");
        httpd_resp_sendstr(request, "{\"ok\":false,\"err\":\"NVS 写入失败\"}");
        return ESP_OK;
    }

    snprintf(s_host, sizeof(s_host), "%s", host);
    snprintf(s_password, sizeof(s_password), "%s", next_password);
    s_port = port;
    s_interval_s = interval;
    s_last_report_ms = 0;  // 新配置后立即发一条

    // 配置变化需要重建客户端
    stop_client();
    if (s_link_up) start_client();

    slog_printf("[MQTT] config saved broker=%s:%u interval=%us", s_host, s_port,
                (unsigned)s_interval_s);
    httpd_resp_set_type(request, "application/json");
    httpd_resp_sendstr(request, "{\"ok\":true}");
    return ESP_OK;
}

static esp_err_t mqtt_publish_handler(httpd_req_t *request) {
    if (!s_online) {
        httpd_resp_set_status(request, "503 Service Unavailable");
        httpd_resp_set_type(request, "application/json");
        httpd_resp_sendstr(request, "{\"ok\":false,\"err\":\"MQTT 未连接\"}");
        return ESP_OK;
    }
    if (s_has_data) publish_report(&s_last_data);
    publish_actuator();
    httpd_resp_set_type(request, "application/json");
    httpd_resp_sendstr(request, "{\"ok\":true}");
    return ESP_OK;
}

void reporter_register_routes(httpd_handle_t server) {
    static const httpd_uri_t routes[] = {
        {.uri = "/api/mqtt", .method = HTTP_GET, .handler = mqtt_status_handler},
        {.uri = "/api/mqtt", .method = HTTP_POST, .handler = mqtt_config_handler},
        {.uri = "/api/mqtt/publish", .method = HTTP_POST, .handler = mqtt_publish_handler},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        httpd_register_uri_handler(server, &routes[i]);
    }
}
