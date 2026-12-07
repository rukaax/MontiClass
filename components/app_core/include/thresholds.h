/**
 * @file thresholds.h
 * @brief 环境告警阈值的共享数据模型（与 Arduino 版逐字段一致，NVS 数据可直接沿用）。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float outdoorLightThresholdPercent;  // 光敏2低于此值才允许自动照明
    float lightHoldPercent;              // 自动照明保持的目标光照率，0..100%
    float mq135Aqi;
    float temperatureC;
    float humidityPercent;
    uint16_t lightingStartMinute;        // 自动调光开始时间，按当天分钟计
    uint16_t lightingEndMinute;          // 自动调光结束时间，支持跨午夜
    uint32_t fanNoPresenceTimeoutSeconds;       // 无人后自动关闭风扇的延时
    uint32_t lightingNoPresenceTimeoutSeconds;  // 无人后自动关闭灯光的延时
} Thresholds;

/** 默认配置与 include/thresholds.h 中一致。 */
void thresholds_defaults(Thresholds *thresholds);

/** 起止相同表示全天允许自动调光；支持跨午夜。 */
static inline bool lighting_schedule_contains_minute(const Thresholds *thresholds,
                                                     uint16_t minute_of_day) {
    const uint16_t start = thresholds->lightingStartMinute;
    const uint16_t end = thresholds->lightingEndMinute;
    if (start == end) return true;
    if (start < end) return minute_of_day >= start && minute_of_day < end;
    return minute_of_day >= start || minute_of_day < end;
}

#ifdef __cplusplus
}
#endif
