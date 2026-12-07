#include "env_control.h"

#include <math.h>

#include "app_util.h"
#include "fan.h"
#include "lighting.h"
#include "rtc_clock.h"
#include "servo.h"

// AQI、温度和湿度超过阈值多少时，分别视为 100% 环境负荷。负荷用于风扇调速，
// 不改变 OLED 和蜂鸣器采用的“刚越过阈值即告警”规则。
#define AIR_LOAD_SPAN_AQI 100.0f
#define TEMPERATURE_LOAD_SPAN_C 6.0f
#define HUMIDITY_LOAD_SPAN_PERCENT 20.0f
#define FAN_MAXIMUM_SPEED_PERCENT 100
#define FAN_MINIMUM_SPEED_PERCENT 40

// 舵机自动控制只有两个位置：正常关闭 0°，三项环境告警中至少两项时打开 180°。
#define SERVO_CLOSED_ANGLE 0
#define SERVO_OPEN_ANGLE 180

// 自动照明保持区：室内光照误差在目标上下 2% 内不调整。
#define LIGHT_DEADBAND_PERCENT 2.0f
#define OUTDOOR_EXIT_HYSTERESIS_PERCENT 1.0f

static bool s_outdoor_dark = false;
static bool s_lighting_presence_recent = true;
static bool s_fan_presence_recent = true;
static bool s_presence_tracking_started = false;
static uint32_t s_last_presence_detected_ms = 0;

static float clampf(float value, float low, float high) {
    if (value < low) return low;
    if (value > high) return high;
    return value;
}

static bool is_above_upper_limit(float value, float threshold, bool sensor_valid) {
    // NAN/Inf 不能参与比较，否则断线或未预热可能误触发执行器。
    return sensor_valid && isfinite(value) && isfinite(threshold) && value > threshold;
}

static float normalized_overshoot(float value, float threshold, float full_load_span,
                                  bool sensor_valid) {
    if (!sensor_valid || !isfinite(value) || !isfinite(threshold) ||
        !isfinite(full_load_span) || full_load_span <= 0.0f) {
        return 0.0f;
    }
    const float excess = value - threshold;
    if (excess <= 0.0f) return 0.0f;
    return clampf(excess / full_load_span, 0.0f, 1.0f);
}

static float automatic_light_load(float light_percent, float hold_percent) {
    // 保持率就是目标光照强度，直接使用比例误差形成连续目标，避免开关式闪烁。
    if (!isfinite(light_percent) || !isfinite(hold_percent) || hold_percent <= 0.0f) {
        return 0.0f;
    }
    return clampf((hold_percent - light_percent) / hold_percent, 0.0f, 1.0f);
}

EnvironmentStatus env_evaluate(const SensorData *data, const Thresholds *thresholds) {
    EnvironmentStatus status = {0};
    if (data == NULL || thresholds == NULL) return status;

    // 光照不产生蜂鸣器告警；光敏1表示室内目标差值，光敏2表示室外欠光程度。
    status.light1Alert = false;
    status.light2Alert = false;
    status.lightAlert = false;
    status.light1Load = automatic_light_load(data->light1Percent, thresholds->lightHoldPercent);
    status.light2Load =
        automatic_light_load(data->light2Percent, thresholds->outdoorLightThresholdPercent);

    // MQ135 预热结束前不产生 AQI 告警或风扇负荷；AHT10 只有本轮读取成功才参与控制。
    status.airAlert =
        is_above_upper_limit(data->mq135AqiEstimate, thresholds->mq135Aqi, data->mq135WarmedUp);
    status.temperatureAlert =
        is_above_upper_limit(data->temperatureC, thresholds->temperatureC, data->thValid);
    status.humidityAlert =
        is_above_upper_limit(data->humidityPercent, thresholds->humidityPercent, data->thValid);
    status.airLoad = normalized_overshoot(data->mq135AqiEstimate, thresholds->mq135Aqi,
                                          AIR_LOAD_SPAN_AQI, data->mq135WarmedUp);
    status.temperatureLoad = normalized_overshoot(data->temperatureC, thresholds->temperatureC,
                                                  TEMPERATURE_LOAD_SPAN_C, data->thValid);
    status.humidityLoad = normalized_overshoot(data->humidityPercent, thresholds->humidityPercent,
                                               HUMIDITY_LOAD_SPAN_PERCENT, data->thValid);
    return status;
}

/** +1 提亮、-1 变暗、0 保持。 */
static int8_t automatic_light_direction(float current_percent, float target_percent) {
    if (!isfinite(current_percent) || !isfinite(target_percent)) return 0;
    if (target_percent <= 0.0f) return -1;
    const float error = target_percent - current_percent;
    if (error > LIGHT_DEADBAND_PERCENT) return 1;
    if (error < -LIGHT_DEADBAND_PERCENT) return -1;
    return 0;
}

bool env_schedule_active(const Thresholds *thresholds) {
    if (thresholds == NULL) return false;
    uint16_t minute_of_day = 0;
    if (!rtc_minute_of_day(&minute_of_day)) return false;
    return lighting_schedule_contains_minute(thresholds, minute_of_day);
}

/** 带 1% 迟滞维护“室外是否够暗”，防止阈值附近来回抖动。 */
static bool update_outdoor_dark_state(float outdoor_percent, float threshold_percent) {
    if (!isfinite(outdoor_percent) || !isfinite(threshold_percent) || threshold_percent <= 0.0f) {
        s_outdoor_dark = false;
        return false;
    }
    if (!s_outdoor_dark) {
        s_outdoor_dark = outdoor_percent < threshold_percent;
    } else {
        const float exit_threshold =
            clampf(threshold_percent + OUTDOOR_EXIT_HYSTERESIS_PERCENT, 0.0f, 100.0f);
        if (outdoor_percent >= exit_threshold) s_outdoor_dark = false;
    }
    return s_outdoor_dark;
}

/** 按用户分别设置的延时维护灯光和风扇的“最近有人”状态。 */
static void update_presence_recent_state(bool presence_detected, const Thresholds *thresholds) {
    const uint32_t now = app_millis();
    if (!s_presence_tracking_started) {
        s_presence_tracking_started = true;
        s_last_presence_detected_ms = now;
    }
    if (presence_detected) s_last_presence_detected_ms = now;
    const uint32_t fan_timeout_ms = thresholds->fanNoPresenceTimeoutSeconds * 1000UL;
    const uint32_t lighting_timeout_ms = thresholds->lightingNoPresenceTimeoutSeconds * 1000UL;
    const uint32_t elapsed = now - s_last_presence_detected_ms;
    s_fan_presence_recent = elapsed < fan_timeout_ms;
    s_lighting_presence_recent = elapsed < lighting_timeout_ms;
}

/** 依据 AQI/温度/湿度负荷合成一个 0..100% 的自动转速目标。 */
static uint8_t automatic_fan_speed(const EnvironmentStatus *status) {
    // 取三项负荷中最大的作为主负荷；其余按 50% 权重叠加。
    const float loads[3] = {status->airLoad, status->temperatureLoad, status->humidityLoad};
    float dominant = 0.0f;
    float total = 0.0f;
    for (int i = 0; i < 3; ++i) {
        if (loads[i] > dominant) dominant = loads[i];
        total += loads[i];
    }
    if (dominant <= 0.0f) return 0;

    const float secondary = total - dominant;
    const float blended = clampf(dominant + secondary * 0.5f, 0.0f, 1.0f);
    const float adjustable_range = (float)(FAN_MAXIMUM_SPEED_PERCENT - FAN_MINIMUM_SPEED_PERCENT);
    return (uint8_t)(FAN_MINIMUM_SPEED_PERCENT + blended * adjustable_range + 0.5f);
}

/** 决定通风舵机开合角度：AQI/温度/湿度三项中至少两项告警才打开。 */
static uint16_t automatic_servo_angle(const EnvironmentStatus *status) {
    const int exceeded = (status->airAlert ? 1 : 0) + (status->temperatureAlert ? 1 : 0) +
                         (status->humidityAlert ? 1 : 0);
    return exceeded >= 2 ? SERVO_OPEN_ANGLE : SERVO_CLOSED_ANGLE;
}

void env_apply_automatic(const EnvironmentStatus *status, const SensorData *data,
                         const Thresholds *thresholds, bool light_sampled) {
    if (status == NULL || data == NULL || thresholds == NULL) return;

    update_presence_recent_state(data->presenceDetected, thresholds);
    const bool lighting_presence_recent = s_lighting_presence_recent;
    const bool fan_presence_recent = s_fan_presence_recent;

    // 每个新光照样本只生成一次“提高、降低、保持”命令，避免对旧数据重复推进 PWM。
    if (light_sampled) {
        if (!env_schedule_active(thresholds) || !lighting_presence_recent) {
            s_outdoor_dark = false;
            lighting_turn_off_automatic();
        } else {
            const bool outdoor_is_dark = update_outdoor_dark_state(
                data->light2Percent, thresholds->outdoorLightThresholdPercent);
            if (!outdoor_is_dark) {
                lighting_turn_off_automatic();
            } else {
                lighting_adjust_automatic(
                    automatic_light_direction(data->light1Percent, thresholds->lightHoldPercent));
            }
        }
    }

    // 自动风扇固定正转；达到无人延时后目标直接归零。手动模式会忽略此处目标。
    fan_apply_automatic(1, fan_presence_recent ? automatic_fan_speed(status) : 0);
    servo_apply_automatic_angle(automatic_servo_angle(status));
}

bool env_outdoor_dark(void) { return s_outdoor_dark; }

bool env_lighting_presence_recent(void) { return s_lighting_presence_recent; }
