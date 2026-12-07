/**
 * @file servo.h
 * @brief SG90 通风舵机：0..180° 对应 500..2500us，支持安装方向反转。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void servo_init(void);
/** 自动模式：只在非手动模式下写入目标角度。 */
void servo_apply_automatic_angle(uint16_t angle);
bool servo_set_manual_angle(uint16_t angle);
void servo_resume_automatic(void);

bool servo_ready(void);
bool servo_manual_mode(void);
uint16_t servo_current_angle(void);

#ifdef __cplusplus
}
#endif
