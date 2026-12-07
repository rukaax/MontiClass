/**
 * @file mcpwm_pwm.h
 * @brief ESP-IDF 新 MCPWM 驱动的最小封装：一个定时器 + 一个操作器 + 若干通道。
 *
 * 风扇和舵机分别使用 group 1 和 group 0，互不影响对方的频率：
 *   - 风扇：20kHz，L9110H 双输入各占一个通道；
 *   - 舵机：50Hz，脉宽 500..2500us 表示 0..180°。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/mcpwm_prelude.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    mcpwm_cmpr_handle_t comparator;
    mcpwm_gen_handle_t generator;
} mcpwm_channel_t;

typedef struct {
    int group_id;
    uint32_t resolution_hz;
    uint32_t period_ticks;
    mcpwm_timer_handle_t timer;
    mcpwm_oper_handle_t oper;
    bool ready;
} mcpwm_pwm_t;

esp_err_t mcpwm_pwm_init(mcpwm_pwm_t *pwm, int group_id, uint32_t resolution_hz,
                         uint32_t period_ticks);
esp_err_t mcpwm_pwm_add_channel(mcpwm_pwm_t *pwm, int gpio, mcpwm_channel_t *channel);
/** 设置通道高电平计数；ticks 为 0 时强制输出低电平。 */
esp_err_t mcpwm_pwm_set_ticks(const mcpwm_pwm_t *pwm, const mcpwm_channel_t *channel, uint32_t ticks);
/** 所有通道配置完成后启动定时器（重复调用无副作用）。 */
void mcpwm_pwm_start(mcpwm_pwm_t *pwm);

#ifdef __cplusplus
}
#endif
