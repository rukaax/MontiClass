/**
 * @file lighting.h
 * @brief 三路 CJ3400 低侧 NMOS LED 的 PWM 控制。
 *
 * 20kHz、10 位分辨率；100% 亮度只对应约 50% 占空比，把 5V 灯带支路的
 * 平均电压限制在 2.5V。硬件仍必须外接限流电阻或恒流驱动。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void lighting_init(void);
/** 自动模式下三路同步增/减/保持一格（direction 取 -1/0/+1）。 */
void lighting_adjust_automatic(int8_t direction);
/** 自动模式条件不满足时立即关闭三路；手动模式不受影响。 */
void lighting_turn_off_automatic(void);
/** WebUI 手动模式：三路各自 0..100%。 */
bool lighting_set_manual(uint8_t led1_percent, uint8_t led2_percent, uint8_t led3_percent);
void lighting_resume_automatic(void);

/** 主循环调用：按 500 ms 的斜率把实际占空比推向目标值，实现缓升/缓降。 */
void lighting_update(void);
bool lighting_ready(void);
bool lighting_manual_mode(void);
uint8_t lighting_brightness_percent(uint8_t led_index);

#ifdef __cplusplus
}
#endif
