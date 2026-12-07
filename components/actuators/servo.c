#include "servo.h"

#include "actuator_lock.h"
#include "board_pins.h"
#include "driver/gpio.h"
#include "mcpwm_pwm.h"
#include "system_log.h"

// 舵机使用 MCPWM group 0，与风扇的 group 1 相互独立。
#define SERVO_GROUP_ID 0
// 2MHz 计数分辨率 => 0.5us/tick；50Hz 周期 = 20ms = 40000 个计数（适配 16 位计数器）。
#define SERVO_RESOLUTION_HZ 2000000U
#define SERVO_PERIOD_TICKS 40000U
#define SERVO_MIN_PULSE_US 500
#define SERVO_MAX_PULSE_US 2500
// 舵机安装方向与逻辑方向相反时交换逻辑角度端点；界面仍显示逻辑角度。
#define SERVO_REVERSE_DIRECTION true

static mcpwm_pwm_t s_pwm;
static mcpwm_channel_t s_channel;

static bool s_ready = false;
static bool s_manual = false;
static bool s_automatic_needs_apply = false;
static uint16_t s_current_angle = 0;

static void write_angle(uint16_t angle) {
    if (!s_ready) return;
    if (angle > 180) angle = 180;

    // 0..180° 线性映射到 500..2500us；安装方向反向时先交换逻辑角度。
    const uint16_t output_angle = SERVO_REVERSE_DIRECTION ? (uint16_t)(180U - angle) : angle;
    const uint32_t pulse_us =
        SERVO_MIN_PULSE_US +
        ((uint32_t)(SERVO_MAX_PULSE_US - SERVO_MIN_PULSE_US) * output_angle) / 180U;
    const esp_err_t result = mcpwm_pwm_set_ticks(&s_pwm, &s_channel, pulse_us * 2U);
    if (result != ESP_OK) {
        slog_printf("[SERVO] PWM write failed angle=%u pulse=%uus err=%d", angle,
                    (unsigned)pulse_us, (int)result);
        return;
    }
    s_current_angle = angle;
}

void servo_init(void) {
    const esp_err_t init =
        mcpwm_pwm_init(&s_pwm, SERVO_GROUP_ID, SERVO_RESOLUTION_HZ, SERVO_PERIOD_TICKS);
    const esp_err_t channel =
        init == ESP_OK ? mcpwm_pwm_add_channel(&s_pwm, kServo, &s_channel) : init;
    if (channel != ESP_OK) {
        slog_printf("[SERVO] ERROR: MCPWM init failed gpio=%d err=%d", kServo, (int)channel);
        return;
    }
    s_ready = true;
    mcpwm_pwm_start(&s_pwm);
    write_angle(0);
    slog_printf("[SERVO] initialized gpio=%d MCPWM group=%d pwm=50Hz pulse=%u..%uus range=0..180deg "
                "reversed=%s",
                kServo, SERVO_GROUP_ID, (unsigned)SERVO_MIN_PULSE_US, (unsigned)SERVO_MAX_PULSE_US,
                SERVO_REVERSE_DIRECTION ? "yes" : "no");
}

void servo_apply_automatic_angle(uint16_t angle) {
    actuators_lock();
    if (!s_ready || s_manual || angle > 180) {
        actuators_unlock();
        return;
    }
    // 目标不变时不重复输出；从手动恢复自动后即使角度相同也强制下发一次。
    if (!s_automatic_needs_apply && angle == s_current_angle) {
        actuators_unlock();
        return;
    }
    write_angle(angle);
    s_automatic_needs_apply = false;
    slog_printf("[SERVO] automatic target=%u deg", angle);
    actuators_unlock();
}

bool servo_set_manual_angle(uint16_t angle) {
    actuators_lock();
    if (!s_ready || angle > 180) {
        actuators_unlock();
        return false;
    }
    s_manual = true;
    write_angle(angle);
    slog_printf("[SERVO] manual target=%u deg", angle);
    actuators_unlock();
    return true;
}

void servo_resume_automatic(void) {
    actuators_lock();
    s_manual = false;
    s_automatic_needs_apply = true;
    actuators_unlock();
    slog_write("[SERVO] automatic threshold control resumed");
}

bool servo_ready(void) {
    actuators_lock();
    const bool value = s_ready;
    actuators_unlock();
    return value;
}

bool servo_manual_mode(void) {
    actuators_lock();
    const bool value = s_manual;
    actuators_unlock();
    return value;
}

uint16_t servo_current_angle(void) {
    actuators_lock();
    const uint16_t value = s_current_angle;
    actuators_unlock();
    return value;
}
