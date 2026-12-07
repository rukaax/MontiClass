#include "sensor_math.h"

#include <math.h>

#include "app_util.h"

typedef struct {
    float raw_ratio;  // 当前 ADC / 开机洁净空气基线
    float aqi;        // 映射后的相对 AQI
} AqiPoint;

// MQ135 没有完成 R0 和气体曲线标定，因此这里不是国家标准 AQI，也不是 ppm。
// 曲线只描述当前 AO 相对本次开机基线的变化，适合趋势观察和本机告警。
static const AqiPoint kRelativeAqiCurve[] = {
    {0.0f, 0.0f},   {1.0f, 50.0f},  {1.25f, 100.0f}, {1.5f, 150.0f},
    {2.0f, 200.0f}, {3.0f, 300.0f}, {4.0f, 400.0f},  {5.0f, 500.0f},
};

static float clampf(float value, float low, float high) {
    if (value < low) return low;
    if (value > high) return high;
    return value;
}

float light_percent_from_raw(uint16_t raw, bool dark_is_high) {
    const float adc_percent = (float)raw * 100.0f / 4095.0f;
    return dark_is_high ? 100.0f - adc_percent : adc_percent;
}

float relative_aqi_from_raw(uint16_t raw, uint16_t baseline_raw) {
    // 基线为 0 时不能做除法；返回 NAN 后控制层会把该读数当作无效，不产生告警。
    if (baseline_raw == 0) return NAN;
    const float ratio = (float)raw / (float)baseline_raw;

    // 在相邻标定点间线性插值，避免 AQI 只能阶梯式跳变。
    const size_t count = sizeof(kRelativeAqiCurve) / sizeof(kRelativeAqiCurve[0]);
    for (size_t i = 1; i < count; ++i) {
        const AqiPoint *lower = &kRelativeAqiCurve[i - 1];
        const AqiPoint *upper = &kRelativeAqiCurve[i];
        if (ratio <= upper->raw_ratio) {
            const float position =
                (ratio - lower->raw_ratio) / (upper->raw_ratio - lower->raw_ratio);
            return clampf(lower->aqi + position * (upper->aqi - lower->aqi), 0.0f, 500.0f);
        }
    }
    return 500.0f;
}
