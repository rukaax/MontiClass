/**
 * @file actuator_command.h
 * @brief 执行器调试指令的共用实现。
 *
 * 80 端口的 WebUI 与 443 端口的局域网 HTTPS API 都接收同样的
 * application/x-www-form-urlencoded 命令，这里保证两边行为与提示完全一致。
 */
#pragma once

#include <stdbool.h>

#include "app_util.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * 执行一条执行器指令。
 * @param body      表单正文（servo_angle / fan_direction / fan_speed /
 *                  led1..3_brightness / buzzer_enabled / mode）
 * @param status    输出的 HTTP 状态行，例如 "200 OK"、"400 Bad Request"
 * @param json_out  输出的 JSON 正文 `{"ok":..,"message":..}`，调用方负责 sbuf_free
 */
void actuator_command_handle(const char *body, const char **status, sbuf *json_out);

#ifdef __cplusplus
}
#endif
