#include "fan.h"

#include "actuator_lock.h"
#include "app_util.h"
#include "board_pins.h"
#include "driver/gpio.h"
#include "esp_rom_gpio.h"
#include "esp_attr.h"
#include "gpio_service.h"
#include "freertos/FreeRTOS.h"
#include "mcpwm_pwm.h"
#include "system_log.h"

// 风扇固定使用 MCPWM group 1，舵机使用 group 0；两个不同频率的外设分属不同单元。
#define FAN_GROUP_ID 1
// 20MHz 计数分辨率 => 50ns/tick。4 线风扇规范推荐 25kHz PWM：周期 800 ticks。
#define FAN_RESOLUTION_HZ 20000000U
#define FAN_PWM_HZ 25000U
#define FAN_PERIOD_TICKS (FAN_RESOLUTION_HZ / FAN_PWM_HZ)

// 自动运行时每 100ms 最多改变 1%，在目标上下 2% 内保持。
#define SPEED_TOLERANCE_PERCENT 2
#define SPEED_STEP_PERCENT 1
#define AUTOMATIC_STEP_INTERVAL_MS 100U
#define MINIMUM_RUNNING_SPEED_PERCENT 40
// 输出级可选接法（详见 fan_init 注释）：
//   0 = 推挽直连（默认，GPIO 高电平=风扇 PWM 高）
//   1 = 引脚开漏（风扇上拉必须 ≤3.3V）
//   2 = 外部 N 沟道 MOS/三极管反相驱动（GPIO 高 = 风扇线低）
#define FAN_PWM_OPEN_DRAIN 0
#define FAN_PWM_INVERTED 0
// 自动模式的回差：告警消失后继续运行 15s 再停，且启动后至少运行 5s。
// 没有这两条时，AQI/温度在阈值附近抖动会让风扇 0<->40% 反复启停。
#define FAN_AUTO_STOP_DELAY_MS 15000U
#define FAN_AUTO_MIN_RUN_MS 5000U
// 连续多少个 500ms 窗口没有 TACH 边沿就提示一次（5s）
#define FAN_TACH_SILENT_WINDOWS 10U

// DBTA0420B2U 的 TACH 每转输出 2 个脉冲（多数 4 线风扇相同）。
// 若实测转速恰好差 2 倍，把这里改成 1 或 4 即可。
#define FAN_TACH_PULSES_PER_REV 2
#define FAN_RPM_WINDOW_MS 500U

static mcpwm_pwm_t s_pwm;
static mcpwm_channel_t s_channel;

static bool s_ready = false;
static bool s_manual = false;
static bool s_automatic_needs_apply = false;
static bool s_running = false;
static uint8_t s_speed = 0;
static uint32_t s_last_log_ms = 0;
static uint32_t s_last_automatic_step_ms = 0;

static portMUX_TYPE s_tach_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile uint32_t s_tach_pulses = 0;
static volatile uint32_t s_tach_edges_total = 0;  // 调试用累计边沿，永不回绕清零
static uint32_t s_window_start_ms = 0;
static uint16_t s_rpm = 0;
static uint32_t s_run_started_ms = 0;
static uint32_t s_last_positive_target_ms = 0;
static uint8_t s_silent_windows = 0;
static bool s_tach_warned = false;

static uint32_t ticks_from_percent(uint8_t percent) {
#if FAN_PWM_INVERTED
    // 外部反相驱动：GPIO 的高电平时间 = 100 - 期望转速
    percent = (uint8_t)(100U - percent);
#endif
    return (uint32_t)percent * FAN_PERIOD_TICKS / 100U;
}

/** TACH 为开漏输出，下降沿代表半个机械周期；中断里只计数，不执行业务。 */
static void IRAM_ATTR tach_isr(void *arg) {
    (void)arg;
    portENTER_CRITICAL_ISR(&s_tach_mux);
    ++s_tach_pulses;
    ++s_tach_edges_total;
    portEXIT_CRITICAL_ISR(&s_tach_mux);
}

static void apply_pwm(uint8_t next_speed) {
    if (!s_ready) return;
    if (next_speed > 100) next_speed = 100;
    const esp_err_t result = mcpwm_pwm_set_ticks(&s_pwm, &s_channel, ticks_from_percent(next_speed));
    if (result != ESP_OK) {
        slog_printf("[FAN] PWM write failed speed=%u err=%d", next_speed, (int)result);
        return;
    }
    s_speed = next_speed;
    s_running = next_speed != 0;
}

void fan_init(void) {
    const esp_err_t init =
        mcpwm_pwm_init(&s_pwm, FAN_GROUP_ID, FAN_RESOLUTION_HZ, FAN_PERIOD_TICKS);
    const esp_err_t channel =
        init == ESP_OK ? mcpwm_pwm_add_channel(&s_pwm, kFanPwm, &s_channel) : init;
    if (channel != ESP_OK) {
        slog_printf("[FAN] ERROR: MCPWM init failed PWM=GPIO%d err=%d", kFanPwm, (int)channel);
        return;
    }
    // 4 线风扇的 PWM 输入内部有上拉（3.3V / 5V / 12V 视型号而定），主机只需拉低。
    // 推挽 3.3V 驱动在部分风扇上会被判定为"高电平不够"，占空比上不去；
    // 若实测风扇上拉是 3.3V，可把下面这个宏改成 1，让引脚以开漏方式输出（更标准的接法）。
    // 注意：上拉若是 5V/12V，禁止开漏直连，会超过 3.3V 焊盘耐压，请用三极管/电平转换。
#if FAN_PWM_OPEN_DRAIN
    gpio_od_enable((gpio_num_t)kFanPwm);
#endif

    s_ready = true;
    mcpwm_pwm_start(&s_pwm);
    apply_pwm(0);

    // TACH：开漏输出，内部上拉，下降沿计数。
    gpio_config_t tach = {
        .pin_bit_mask = 1ULL << kFanTach,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    gpio_config(&tach);
    app_gpio_isr_service_install();
    const esp_err_t isr_result = gpio_isr_handler_add((gpio_num_t)kFanTach, tach_isr, NULL);
    if (isr_result != ESP_OK) {
        slog_printf("[FAN] WARN: TACH ISR not attached (GPIO%d): %s", kFanTach,
                    esp_err_to_name(isr_result));
    }

    s_window_start_ms = app_millis();
    slog_printf("[FAN] initialized AVC 4-wire PWM=GPIO%d %uHz TACH=GPIO%d %u pulses/rev", kFanPwm,
                (unsigned)FAN_PWM_HZ, kFanTach, (unsigned)FAN_TACH_PULSES_PER_REV);
}

void fan_update(void) {
    actuators_lock();
    const uint32_t now = app_millis();
    const uint32_t elapsed = now - s_window_start_ms;
    if (elapsed >= FAN_RPM_WINDOW_MS) {
        uint32_t pulses;
        portENTER_CRITICAL(&s_tach_mux);
        pulses = s_tach_pulses;
        s_tach_pulses = 0;
        portEXIT_CRITICAL(&s_tach_mux);

        // RPM = 脉冲数 / 每转脉冲数 / 秒 * 60
        uint32_t rpm = 0;
        if (elapsed > 0 && pulses > 0) {
            rpm = (uint32_t)(((uint64_t)pulses * 60000ULL) /
                             ((uint64_t)FAN_TACH_PULSES_PER_REV * elapsed));
        }
        s_rpm = (uint16_t)(rpm > 65535U ? 65535U : rpm);
        s_window_start_ms = now;

        // 有转速指令但连续多个窗口收不到边沿：多半是 FG 线没接/接错或缺少上拉。
        if (pulses == 0 && s_speed >= 20) {
            if (s_silent_windows < FAN_TACH_SILENT_WINDOWS) ++s_silent_windows;
            if (s_silent_windows >= FAN_TACH_SILENT_WINDOWS && !s_tach_warned) {
                s_tach_warned = true;
                slog_printf("[FAN] speed=%u%% but no TACH edges (GPIO%d); check FG wire/pull-up",
                            s_speed, kFanTach);
            }
        } else if (pulses > 0) {
            s_silent_windows = 0;
            s_tach_warned = false;
        }
    }
    actuators_unlock();
}

void fan_apply_automatic(int8_t next_direction, uint8_t desired_speed) {
    (void)next_direction;  // 4 线风扇没有方向控制
    actuators_lock();
    if (!s_ready || s_manual || desired_speed > 100) {
        actuators_unlock();
        return;
    }
    if (desired_speed != 0 && desired_speed < MINIMUM_RUNNING_SPEED_PERCENT) {
        desired_speed = MINIMUM_RUNNING_SPEED_PERCENT;
    }

    const uint32_t now = app_millis();
    if (now - s_last_log_ms >= 2000) {
        slog_printf("[FAN] automatic target=%u%% current=%u%% rpm=%u", desired_speed, s_speed,
                    (unsigned)s_rpm);
        s_last_log_ms = now;
    }

    if (desired_speed > 0) s_last_positive_target_ms = now;

    // 停机不是立刻执行：告警消失后继续吹 15s，且启动后至少运行 5s，避免阈值抖动导致反复启停。
    if (desired_speed == 0) {
        if (s_speed == 0) {
            s_automatic_needs_apply = false;
            actuators_unlock();
            return;
        }
        const bool hold_by_signal = now - s_last_positive_target_ms < FAN_AUTO_STOP_DELAY_MS;
        const bool hold_by_min_run = now - s_run_started_ms < FAN_AUTO_MIN_RUN_MS;
        if (hold_by_signal || hold_by_min_run) {
            if (s_speed > MINIMUM_RUNNING_SPEED_PERCENT) apply_pwm(MINIMUM_RUNNING_SPEED_PERCENT);
            actuators_unlock();
            return;
        }
        apply_pwm(0);
        s_automatic_needs_apply = false;
        actuators_unlock();
        return;
    }
    if (s_speed < MINIMUM_RUNNING_SPEED_PERCENT) {
        apply_pwm(MINIMUM_RUNNING_SPEED_PERCENT);
        s_run_started_ms = now;
        s_last_automatic_step_ms = now;
        s_automatic_needs_apply = false;
        actuators_unlock();
        return;
    }

    const uint8_t delta = desired_speed > s_speed ? desired_speed - s_speed : s_speed - desired_speed;
    if (delta <= SPEED_TOLERANCE_PERCENT) {
        s_automatic_needs_apply = false;
        actuators_unlock();
        return;
    }
    if (!s_automatic_needs_apply &&
        now - s_last_automatic_step_ms < AUTOMATIC_STEP_INTERVAL_MS) {
        actuators_unlock();
        return;
    }

    const uint8_t next_speed = desired_speed > s_speed ? (uint8_t)(s_speed + SPEED_STEP_PERCENT)
                                                       : (uint8_t)(s_speed - SPEED_STEP_PERCENT);
    apply_pwm(next_speed);
    s_last_automatic_step_ms = now;
    s_automatic_needs_apply = false;
    actuators_unlock();
}

bool fan_set_manual(int8_t next_direction, uint8_t speed_percent) {
    (void)next_direction;  // 忽略方向：4 线风扇只有一路 PWM
    actuators_lock();
    if (!s_ready || speed_percent > 100) {
        actuators_unlock();
        return false;
    }
    s_manual = true;
    // 手动模式直接写占空比，不做 40% 起转保护，方便调试。
    apply_pwm(speed_percent);
    slog_printf("[FAN] manual speed=%u%% rpm=%u", speed_percent, (unsigned)s_rpm);
    actuators_unlock();
    return true;
}

void fan_resume_automatic(void) {
    actuators_lock();
    s_manual = false;
    s_automatic_needs_apply = true;
    actuators_unlock();
    slog_write("[FAN] automatic threshold control resumed");
}

bool fan_ready(void) {
    actuators_lock();
    const bool value = s_ready;
    actuators_unlock();
    return value;
}

bool fan_manual_mode(void) {
    actuators_lock();
    const bool value = s_manual;
    actuators_unlock();
    return value;
}

bool fan_running(void) {
    actuators_lock();
    const bool value = s_running;
    actuators_unlock();
    return value;
}

int8_t fan_direction(void) { return 1; }

uint8_t fan_speed_percent(void) {
    actuators_lock();
    const uint8_t value = s_speed;
    actuators_unlock();
    return value;
}

uint32_t fan_tach_edges(void) {
    portENTER_CRITICAL(&s_tach_mux);
    const uint32_t edges = s_tach_edges_total;
    portEXIT_CRITICAL(&s_tach_mux);
    return edges;
}

uint16_t fan_duty_ticks(void) { return (uint16_t)ticks_from_percent(s_speed); }

uint16_t fan_rpm(void) {
    actuators_lock();
    const uint16_t value = s_rpm;
    actuators_unlock();
    return value;
}
