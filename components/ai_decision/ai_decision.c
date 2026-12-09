#include "ai_decision.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ai_mode.h"
#include "app_util.h"
#include "buzzer.h"
#include "cJSON.h"
#include "esp_http_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "fan.h"
#include "gts_root_r1_cross_pem.h"
#include "lighting.h"
#include "reporter.h"
#include "rtc_clock.h"
#include "sensors.h"
#include "servo.h"
#include "system_log.h"

static SemaphoreHandle_t s_lock = NULL;
static volatile bool s_running = false;
static bool s_last_success = false;
static char s_last_iso[40];
static char s_last_reason[192];
static char s_last_error[192];
static uint32_t s_last_run_ms = 0;
static uint32_t s_seen_trigger = 0;

static void copy_text(char *dst, size_t size, const char *src) {
    if (dst == NULL || size == 0) return;
    snprintf(dst, size, "%s", src != NULL ? src : "");
}

static void set_result(bool ok, const char *reason, const char *error) {
    s_last_success = ok;
    copy_text(s_last_reason, sizeof(s_last_reason), reason);
    copy_text(s_last_error, sizeof(s_last_error), error);
    rtc_iso_string(s_last_iso, sizeof(s_last_iso));
}

static cJSON *build_state(void) {
    SensorData data;
    sensors_snapshot(&data);
    cJSON *root = cJSON_CreateObject();
    cJSON *state = cJSON_AddObjectToObject(root, "state");
    if (state == NULL) {
        cJSON_Delete(root);
        return NULL;
    }
    if (data.thValid && isfinite(data.temperatureC)) cJSON_AddNumberToObject(state, "temperature", data.temperatureC);
    if (data.thValid && isfinite(data.humidityPercent)) cJSON_AddNumberToObject(state, "humidity", data.humidityPercent);
    if (data.mq135WarmedUp && isfinite(data.mq135AqiEstimate)) cJSON_AddNumberToObject(state, "aqi", data.mq135AqiEstimate);
    if (data.pressureValid && isfinite(data.pressureHpa)) cJSON_AddNumberToObject(state, "pressure", data.pressureHpa);
    cJSON_AddNumberToObject(state, "light1", data.light1Percent);
    cJSON_AddNumberToObject(state, "light2", data.light2Percent);
    cJSON_AddBoolToObject(state, "presence", data.presenceDetected);
    cJSON_AddNumberToObject(state, "fan_rpm", fan_rpm());
    char time_iso[40];
    rtc_iso_string(time_iso, sizeof(time_iso));
    if (time_iso[0] != '\0') cJSON_AddStringToObject(state, "time", time_iso);
    const time_t now_epoch = time(NULL);
    if (now_epoch > 1700000000) cJSON_AddNumberToObject(state, "timestamp", (double)now_epoch);

    cJSON *act = cJSON_AddObjectToObject(state, "actuator");
    if (act == NULL) {
        cJSON_Delete(root);
        return NULL;
    }
    cJSON_AddNumberToObject(act, "led1", lighting_brightness_percent(1));
    cJSON_AddNumberToObject(act, "led2", lighting_brightness_percent(2));
    cJSON_AddNumberToObject(act, "led3", lighting_brightness_percent(3));
    cJSON_AddNumberToObject(act, "fan_percent", fan_speed_percent());
    cJSON_AddNumberToObject(act, "servo_angle", servo_current_angle());
    cJSON_AddBoolToObject(act, "buzzer", buzzer_enabled());
    return root;
}

bool ai_decision_run(char *reason, size_t reason_size, char *error, size_t error_size) {
    if (s_lock == NULL) s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        copy_text(error, error_size, "AI 锁初始化失败");
        return false;
    }
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(1000)) != pdTRUE) {
        copy_text(error, error_size, "AI 正在执行");
        return false;
    }
    s_running = true;
    bool ok = false;
    char local_error[192] = {0};
    char local_reason[192] = {0};

    cJSON *state_root = build_state();
    char *payload = state_root != NULL ? cJSON_PrintUnformatted(state_root) : NULL;
    cJSON_Delete(state_root);
    if (payload == NULL) {
        copy_text(local_error, sizeof(local_error), "内存不足");
        goto out;
    }

    MqttStatus mqtt = reporter_status();
    char host[sizeof(mqtt.broker)];
    snprintf(host, sizeof(host), "%s", mqtt.broker);
    char *slash = strchr(host, '/');
    if (slash != NULL) *slash = '\0';
    const char *password = reporter_device_password();
    if (host[0] == '\0') {
        copy_text(local_error, sizeof(local_error), "MQTT 未配置，无法定位平台地址");
        goto out;
    }
    if (password == NULL || password[0] == '\0') {
        copy_text(local_error, sizeof(local_error), "设备密钥未配置");
        goto out;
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
        copy_text(local_error, sizeof(local_error), "HTTP 客户端初始化失败");
        goto out;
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
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    if (response == NULL) {
        copy_text(local_error, sizeof(local_error), "AI 服务请求失败");
        goto out;
    }

    cJSON *parsed = cJSON_Parse(response);
    free(response);
    if (parsed == NULL) {
        copy_text(local_error, sizeof(local_error), "AI 返回格式错误");
        goto out;
    }
    cJSON *data_obj = cJSON_GetObjectItem(parsed, "data");
    cJSON *act = data_obj ? cJSON_GetObjectItem(data_obj, "actuator") : NULL;
    if (act == NULL) {
        cJSON *msg = data_obj ? cJSON_GetObjectItem(data_obj, "message") : NULL;
        copy_text(local_error, sizeof(local_error), cJSON_IsString(msg) ? msg->valuestring : "AI 未返回执行器配置");
        cJSON_Delete(parsed);
        goto out;
    }
    cJSON *l1 = cJSON_GetObjectItem(act, "led1");
    cJSON *l2 = cJSON_GetObjectItem(act, "led2");
    cJSON *l3 = cJSON_GetObjectItem(act, "led3");
    cJSON *fan = cJSON_GetObjectItem(act, "fan_percent");
    cJSON *angle = cJSON_GetObjectItem(act, "servo_angle");
    cJSON *buzzer = cJSON_GetObjectItem(act, "buzzer");
    if (!cJSON_IsNumber(l1) || !cJSON_IsNumber(l2) || !cJSON_IsNumber(l3) ||
        !cJSON_IsNumber(fan) || !cJSON_IsNumber(angle) || !cJSON_IsBool(buzzer)) {
        copy_text(local_error, sizeof(local_error), "AI 返回字段不完整");
        cJSON_Delete(parsed);
        goto out;
    }
    ok = lighting_set_manual((uint8_t)l1->valueint, (uint8_t)l2->valueint,
                             (uint8_t)l3->valueint) &&
         fan_set_manual(1, (uint8_t)fan->valueint) &&
         servo_set_manual_angle((uint16_t)angle->valueint) &&
         buzzer_set_enabled(cJSON_IsTrue(buzzer));
    cJSON *reason_item = data_obj ? cJSON_GetObjectItem(data_obj, "reason") : NULL;
    if (cJSON_IsString(reason_item)) copy_text(local_reason, sizeof(local_reason), reason_item->valuestring);
    cJSON_Delete(parsed);
    if (!ok) copy_text(local_error, sizeof(local_error), "执行器应用失败");

out:
    if (payload != NULL) cJSON_free(payload);
    s_running = false;
    s_last_run_ms = app_millis();
    set_result(ok, local_reason, local_error);
    copy_text(reason, reason_size, local_reason);
    copy_text(error, error_size, local_error);
    xSemaphoreGive(s_lock);
    if (ok) {
        slog_printf("[AI] decision applied: %s", local_reason);
    } else {
        slog_printf("[AI] decision failed: %s", local_error);
    }
    return ok;
}

static void ai_decision_task(void *arg) {
    (void)arg;
    for (;;) {
        const bool enabled = ai_mode_enabled();
        const uint32_t trigger = ai_mode_trigger_seq();
        const MqttStatus status = reporter_status();
        if (enabled && status.online) {
            const uint32_t now = app_millis();
            const uint32_t interval_ms = ai_mode_interval_seconds() * 1000UL;
            const bool due = s_last_run_ms == 0 || now - s_last_run_ms >= interval_ms;
            if (trigger != s_seen_trigger || due) {
                s_seen_trigger = trigger;
                char reason[192], error[192];
                ai_decision_run(reason, sizeof(reason), error, sizeof(error));
            }
        } else {
            s_seen_trigger = trigger;
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void ai_decision_begin(void) {
    ai_mode_begin();
    if (s_lock == NULL) s_lock = xSemaphoreCreateMutex();
    xTaskCreate(ai_decision_task, "ai_decision", 8192, NULL, 3, NULL);
    slog_printf("[AI] decision task started enabled=%d interval=%us",
                ai_mode_enabled() ? 1 : 0, (unsigned)ai_mode_interval_seconds());
}

bool ai_decision_last_success(void) { return s_last_success; }
void ai_decision_last_run_iso(char *out, size_t out_size) { copy_text(out, out_size, s_last_iso); }
void ai_decision_last_reason(char *out, size_t out_size) { copy_text(out, out_size, s_last_reason); }
void ai_decision_last_error(char *out, size_t out_size) { copy_text(out, out_size, s_last_error); }
