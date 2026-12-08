#include "lighting.h"

#include <stddef.h>

#include "actuator_lock.h"
#include "app_util.h"
#include "board_pins.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "system_log.h"

// 20kHz 高于常见可闻频段，避免灯具或线路在 PWM 开关时产生明显啸叫。
#define PWM_FREQUENCY_HZ 20000
#define SPEED_MODE LEDC_LOW_SPEED_MODE
#define RESOLUTION LEDC_TIMER_10_BIT
#define PWM_FULL_SCALE_DUTY 1023U
// 灯带为 5V 规格，100% 亮度直接使用满占空比。
// （早期版本按 3V 灯珠把平均电压限制在 2.5V，只用到 512/1023；现已移除该限制。）
#define PWM_MAX_DUTY ((uint16_t)PWM_FULL_SCALE_DUTY)
// 自动模式每个新光照样本最多调整 1% 亮度。
#define AUTOMATIC_DUTY_STEP ((uint16_t)(((uint32_t)PWM_MAX_DUTY + 50U) / 100U))
// 软件缓升/缓降：0% <-> 100% 用 500 ms 走完，避免手动滑杆和自动开关灯时出现台阶。
#define LIGHT_RAMP_MS 500U

// 三路 LED 各占一个独立的 LEDC 定时器，写入任一路不会影响另外两路；
// 蜂鸣器使用通道 0 / 定时器 0，因此 LED 从通道 1 开始分配。
static const ledc_channel_t kChannels[3] = {LEDC_CHANNEL_1, LEDC_CHANNEL_2, LEDC_CHANNEL_3};
static const ledc_timer_t kTimers[3] = {LEDC_TIMER_1, LEDC_TIMER_2, LEDC_TIMER_3};
static const int kPins[3] = {kLed1, kLed2, kLed3};

static bool s_ready = false;
static bool s_manual = false;
static uint16_t s_duties[3] = {0, 0, 0};   // 当前实际输出的占空比
static uint16_t s_targets[3] = {0, 0, 0};  // 目标占空比，由 update 逐步逼近
static uint32_t s_last_log_ms = 0;
static uint32_t s_last_update_ms = 0;

static uint16_t duty_from_percent(float brightness_percent) {
    if (brightness_percent < 0.0f) brightness_percent = 0.0f;
    if (brightness_percent > 100.0f) brightness_percent = 100.0f;
    return (uint16_t)(brightness_percent * (float)PWM_MAX_DUTY / 100.0f + 0.5f);
}

static void write_duty(int index, uint16_t next_duty) {
    if (next_duty == s_duties[index]) return;  // 相同占空比不重复写寄存器
    ledc_set_duty(SPEED_MODE, kChannels[index], next_duty);
    ledc_update_duty(SPEED_MODE, kChannels[index]);
    s_duties[index] = next_duty;
}

static uint16_t adjusted_automatic_duty(int direction, uint16_t current_duty) {
    if (direction > 0) {
        const uint32_t stepped = (uint32_t)current_duty + AUTOMATIC_DUTY_STEP;
        return (uint16_t)(stepped < PWM_MAX_DUTY ? stepped : PWM_MAX_DUTY);
    }
    if (direction < 0) {
        return current_duty > AUTOMATIC_DUTY_STEP ? (uint16_t)(current_duty - AUTOMATIC_DUTY_STEP)
                                                  : 0;
    }
    return current_duty;
}

void lighting_init(void) {
    // 先把输出锁存器设为 LOW，再切换为 OUTPUT，避免启动瞬间 Gate 浮空闪灯。
    for (int index = 0; index < 3; ++index) {
        gpio_set_level((gpio_num_t)kPins[index], 0);
        gpio_set_direction((gpio_num_t)kPins[index], GPIO_MODE_OUTPUT);
    }

    for (int index = 0; index < 3; ++index) {
        ledc_timer_config_t timer = {0};
        timer.speed_mode = SPEED_MODE;
        timer.duty_resolution = RESOLUTION;
        timer.timer_num = kTimers[index];
        timer.freq_hz = PWM_FREQUENCY_HZ;
        timer.clk_cfg = LEDC_AUTO_CLK;
        if (ledc_timer_config(&timer) != ESP_OK) {
            slog_printf("[LIGHT] ERROR: LEDC timer %d init failed", (int)kTimers[index]);
            return;
        }
        ledc_channel_config_t channel = {0};
        channel.gpio_num = kPins[index];
        channel.speed_mode = SPEED_MODE;
        channel.channel = kChannels[index];
        channel.timer_sel = kTimers[index];
        channel.duty = 0;
        channel.hpoint = 0;
        if (ledc_channel_config(&channel) != ESP_OK) {
            slog_printf("[LIGHT] ERROR: LEDC channel %d init failed", (int)kChannels[index]);
            return;
        }
    }

    s_duties[0] = s_duties[1] = s_duties[2] = 0;
    s_targets[0] = s_targets[1] = s_targets[2] = 0;
    s_last_update_ms = app_millis();
    s_ready = true;
    slog_printf("[LIGHT] initialized LED1=GPIO%d LED2=GPIO%d LED3=GPIO%d pwm=%luHz resolution=10bit "
                "maxDuty=%u/%u (100%% = full 5V)",
                kLed1, kLed2, kLed3, (unsigned long)PWM_FREQUENCY_HZ,
                (unsigned)PWM_MAX_DUTY, (unsigned)PWM_FULL_SCALE_DUTY);
}

void lighting_adjust_automatic(int8_t direction) {
    actuators_lock();
    if (!s_ready || s_manual || direction < -1 || direction > 1) {
        actuators_unlock();
        return;
    }
    // 以 LED2 作为同步基准，三路保持同一目标占空比；实际输出由 lighting_update 缓动。
    const uint16_t synchronized_duty = adjusted_automatic_duty(direction, s_targets[1]);
    s_targets[0] = s_targets[1] = s_targets[2] = synchronized_duty;

    const uint32_t now = app_millis();
    if (now - s_last_log_ms >= 2000) {
        slog_printf("[LIGHT] automatic dir=%d synchronizedDuty=%u", (int)direction,
                    synchronized_duty);
        s_last_log_ms = now;
    }
    actuators_unlock();
}

void lighting_turn_off_automatic(void) {
    actuators_lock();
    if (!s_ready || s_manual) {
        actuators_unlock();
        return;
    }
    s_targets[0] = s_targets[1] = s_targets[2] = 0;
    actuators_unlock();
}

bool lighting_set_manual(uint8_t led1_percent, uint8_t led2_percent, uint8_t led3_percent) {
    actuators_lock();
    if (!s_ready || led1_percent > 100 || led2_percent > 100 || led3_percent > 100) {
        actuators_unlock();
        return false;
    }
    s_manual = true;
    s_targets[0] = duty_from_percent((float)led1_percent);
    s_targets[1] = duty_from_percent((float)led2_percent);
    s_targets[2] = duty_from_percent((float)led3_percent);
    slog_printf("[LIGHT] manual target LED1=%u%%(duty=%u) LED2=%u%%(duty=%u) LED3=%u%%(duty=%u)",
                led1_percent, s_targets[0], led2_percent, s_targets[1], led3_percent, s_targets[2]);
    actuators_unlock();
    return true;
}

void lighting_resume_automatic(void) {
    actuators_lock();
    s_manual = false;
    actuators_unlock();
    slog_write("[LIGHT] automatic light-sensor control resumed");
}

void lighting_update(void) {
    actuators_lock();
    if (!s_ready) {
        actuators_unlock();
        return;
    }

    const uint32_t now = app_millis();
    const uint32_t elapsed = now - s_last_update_ms;
    if (elapsed == 0) {
        actuators_unlock();
        return;
    }
    s_last_update_ms = now;

    // 按经过的时间计算本 tick 允许的最大步进；主循环偶尔被传感器阻塞也不会跳变。
    uint32_t max_step = ((uint32_t)PWM_MAX_DUTY * elapsed) / LIGHT_RAMP_MS;
    if (max_step == 0) max_step = 1;

    for (int index = 0; index < 3; ++index) {
        const uint16_t target = s_targets[index];
        uint16_t current = s_duties[index];
        if (current < target) {
            const uint16_t remain = (uint16_t)(target - current);
            current = (remain <= max_step) ? target : (uint16_t)(current + max_step);
        } else if (current > target) {
            const uint16_t remain = (uint16_t)(current - target);
            current = (remain <= max_step) ? target : (uint16_t)(current - max_step);
        }
        write_duty(index, current);
    }
    actuators_unlock();
}

bool lighting_ready(void) {
    actuators_lock();
    const bool value = s_ready;
    actuators_unlock();
    return value;
}

bool lighting_manual_mode(void) {
    actuators_lock();
    const bool value = s_manual;
    actuators_unlock();
    return value;
}

uint8_t lighting_brightness_percent(uint8_t led_index) {
    actuators_lock();
    uint8_t percent = 0;
    if (led_index >= 1 && led_index <= 3) {
        const uint16_t duty = s_targets[led_index - 1];
        percent = (uint8_t)(((uint32_t)duty * 100U + PWM_MAX_DUTY / 2U) / PWM_MAX_DUTY);
    }
    actuators_unlock();
    return percent;
}
