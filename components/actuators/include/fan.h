/**
 * @file fan.h
 * @brief AVC DBTA0420B2U 4 线风扇：PWM 调速 + TACH 转速反馈。
 *
 * 相比原 L9110H 方案：
 *   - 只有一路 PWM（GPIO42，25 kHz），没有方向控制（4 线风扇不支持反转）；
 *   - TACH（GPIO41）用于测转速，WebUI 与 /api/actuator 会返回 fanRpm。
 * 为保持接口兼容，direction 参数仍然保留但被忽略（恒为正转）。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void fan_init(void);
/** 主循环调用：每 500ms 用 TACH 脉冲数换算一次转速。 */
void fan_update(void);
/** 自动模式：每 100ms 向目标调整 1%，目标上下 2% 内保持；起停单独处理。 */
void fan_apply_automatic(int8_t direction, uint8_t speed_percent);
bool fan_set_manual(int8_t direction, uint8_t speed_percent);
void fan_resume_automatic(void);

bool fan_ready(void);
bool fan_manual_mode(void);
bool fan_running(void);
/** 4 线风扇恒为正转（+1），保留该接口是为了与 WebUI/API 字段兼容。 */
int8_t fan_direction(void);
uint8_t fan_speed_percent(void);
/** 最近窗口内的实测转速（RPM）；未接 TACH 时恒为 0。 */
uint16_t fan_rpm(void);
/** 上电以来累计的 TACH 边沿数（调试用；风扇转动时应持续增长）。 */
uint32_t fan_tach_edges(void);
/** 当前写入 MCPWM 的高电平 ticks（0..800，对应 0..100%）。 */
uint16_t fan_duty_ticks(void);

#ifdef __cplusplus
}
#endif
