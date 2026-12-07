/**
 * @file buzzer.h
 * @brief 环境超限时的非阻塞蜂鸣器报警（低电平触发无源模块）。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void buzzer_init(void);
/** 每个 bit 代表一个告警项目；某 bit 从 0 变为 1 时只鸣叫一次。 */
void buzzer_update(uint8_t active_alert_mask);
/** I2C 设备连接超时后发出两声短报警。 */
void buzzer_alarm_two_beep(void);
bool buzzer_enabled(void);
/** 仅在 NVS 持久化成功后切换状态；关闭时立即停止当前鸣叫。 */
bool buzzer_set_enabled(bool enabled);

#ifdef __cplusplus
}
#endif
