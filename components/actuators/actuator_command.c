#include "actuator_command.h"

#include <stdlib.h>
#include <string.h>

#include "buzzer.h"
#include "fan.h"
#include "http_form.h"
#include "lighting.h"
#include "servo.h"
#include "system_log.h"

static void reply(const char *status, const char *message, const char **out_status, sbuf *json_out) {
    *out_status = status;
    sbuf_init(json_out);
    sbuf_appendf(json_out, "{\"ok\":%s,\"message\":", strcmp(status, "200 OK") == 0 ? "true" : "false");
    sbuf_append_json_string(json_out, message);
    sbuf_append(json_out, "}");
}

void actuator_command_handle(const char *body, const char **status, sbuf *json_out) {
    if (body == NULL) body = "";
    char value[64];

    if (http_form_get(body, "mode", value, sizeof(value))) {
        const bool all = strcmp(value, "auto") == 0;
        const bool servo = all || strcmp(value, "servo_auto") == 0;
        const bool fan = all || strcmp(value, "fan_auto") == 0;
        const bool lighting = all || strcmp(value, "lighting_auto") == 0;
        if (!servo && !fan && !lighting) {
            reply("400 Bad Request", "未知的自动控制模式", status, json_out);
            return;
        }
        if (servo) servo_resume_automatic();
        if (fan) fan_resume_automatic();
        if (lighting) lighting_resume_automatic();
        reply("200 OK", "已恢复自动控制", status, json_out);
        return;
    }

    bool changed = false;
    sbuf message;
    sbuf_init(&message);

    char angle_text[16];
    if (http_form_get(body, "angle", angle_text, sizeof(angle_text)) ||
        http_form_get(body, "servo_angle", angle_text, sizeof(angle_text))) {
        const int angle = atoi(angle_text);
        if (angle < 0 || angle > 180) {
            sbuf_free(&message);
            reply("400 Bad Request", "舵机角度必须在 0 到 180 之间", status, json_out);
            return;
        }
        if (!servo_set_manual_angle((uint16_t)angle)) {
            sbuf_free(&message);
            reply("503 Service Unavailable", "舵机 PWM 尚未就绪", status, json_out);
            return;
        }
        changed = true;
        sbuf_appendf(&message, "舵机已转到 %d 度", angle);
    }

    char direction_text[16];
    char speed_text[16];
    const bool has_direction = http_form_get(body, "fan_direction", direction_text, sizeof(direction_text));
    const bool has_speed = http_form_get(body, "fan_speed", speed_text, sizeof(speed_text));
    if (has_direction || has_speed) {
        const int requested_direction = has_direction ? atoi(direction_text) : fan_direction();
        const int requested_speed = has_speed ? atoi(speed_text) : fan_speed_percent();
        const bool stop_command = requested_direction == 0 && requested_speed == 0;
        if ((!stop_command && requested_direction != -1 && requested_direction != 1) ||
            requested_speed < 0 || requested_speed > 100) {
            sbuf_free(&message);
            reply("400 Bad Request", "风扇方向必须为 -1/1，速度为 0 到 100", status, json_out);
            return;
        }
        const int8_t direction =
            stop_command ? (fan_direction() == 0 ? 1 : fan_direction())
                         : (int8_t)requested_direction;
        if (!fan_set_manual(direction, (uint8_t)requested_speed)) {
            sbuf_free(&message);
            reply("503 Service Unavailable", "风扇 PWM 尚未就绪", status, json_out);
            return;
        }
        changed = true;
        if (message.len != 0) sbuf_append(&message, "；");
        if (requested_speed == 0) {
            sbuf_append(&message, "风扇已停止");
        } else {
            // 4 线风扇只有一路 PWM，忽略方向参数。
            sbuf_appendf(&message, "风扇 %d%%", requested_speed);
        }
    }

    char led1_text[16];
    char led2_text[16];
    char led3_text[16];
    const bool has1 = http_form_get(body, "led1_brightness", led1_text, sizeof(led1_text));
    const bool has2 = http_form_get(body, "led2_brightness", led2_text, sizeof(led2_text));
    const bool has3 = http_form_get(body, "led3_brightness", led3_text, sizeof(led3_text));
    if (has1 || has2 || has3) {
        const int led1 = has1 ? atoi(led1_text) : lighting_brightness_percent(1);
        const int led2 = has2 ? atoi(led2_text) : lighting_brightness_percent(2);
        const int led3 = has3 ? atoi(led3_text) : lighting_brightness_percent(3);
        if (led1 < 0 || led1 > 100 || led2 < 0 || led2 > 100 || led3 < 0 || led3 > 100) {
            sbuf_free(&message);
            reply("400 Bad Request", "LED 亮度必须在 0 到 100 之间", status, json_out);
            return;
        }
        if (!lighting_set_manual((uint8_t)led1, (uint8_t)led2, (uint8_t)led3)) {
            sbuf_free(&message);
            reply("503 Service Unavailable", "LED PWM 尚未就绪", status, json_out);
            return;
        }
        changed = true;
        if (message.len != 0) sbuf_append(&message, "；");
        sbuf_appendf(&message, "LED 亮度 %d/%d/%d%%", led1, led2, led3);
    }

    if (http_form_get(body, "buzzer_enabled", value, sizeof(value))) {
        if (strcmp(value, "0") != 0 && strcmp(value, "1") != 0 && strcmp(value, "false") != 0 &&
            strcmp(value, "true") != 0) {
            sbuf_free(&message);
            reply("400 Bad Request", "蜂鸣器状态必须为 0 或 1", status, json_out);
            return;
        }
        const bool enabled = strcmp(value, "1") == 0 || strcmp(value, "true") == 0;
        if (!buzzer_set_enabled(enabled)) {
            sbuf_free(&message);
            reply("500 Internal Server Error", "蜂鸣器设置写入 NVS 失败", status, json_out);
            return;
        }
        changed = true;
        if (message.len != 0) sbuf_append(&message, "；");
        sbuf_append(&message, enabled ? "蜂鸣器已启用" : "蜂鸣器已停用");
    }

    if (!changed) {
        sbuf_free(&message);
        reply("400 Bad Request", "没有可执行的调试参数", status, json_out);
        return;
    }
    reply("200 OK", sbuf_str(&message), status, json_out);
    sbuf_free(&message);
}
