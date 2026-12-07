/**
 * @file env_control.h
 * @brief 环境状态判定与自动控制策略。
 *
 * 与 Arduino 版 src/main.cpp 的策略段一一对应：所有阈值比较、负荷归一化、
 * 自动照明/风扇/舵机决策集中在这里，显示层和网络层只读取结果。
 */
#pragma once

#include <stdbool.h>

#include "sensors.h"
#include "thresholds.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool light1Alert;
    bool light2Alert;
    bool lightAlert;
    bool airAlert;
    bool temperatureAlert;
    bool humidityAlert;
    // 归一化负荷 0..1；无效读数对应的负荷始终为 0。
    float light1Load;
    float light2Load;
    float airLoad;
    float temperatureLoad;
    float humidityLoad;
} EnvironmentStatus;

/** 依据传感器快照与阈值计算告警位与负荷。 */
EnvironmentStatus env_evaluate(const SensorData *data, const Thresholds *thresholds);

/** 把自动目标下发给 LED / 风扇 / 舵机；light_sampled 表示本轮有新光照样本。 */
void env_apply_automatic(const EnvironmentStatus *status, const SensorData *data,
                         const Thresholds *thresholds, bool light_sampled);

/** 自动照明的两个内部状态，供 /api/lighting-config 与 OLED 设置页读取。 */
bool env_outdoor_dark(void);
bool env_lighting_presence_recent(void);

/** 当前 RTC 时间是否落在用户配置的自动调光时段内。 */
bool env_schedule_active(const Thresholds *thresholds);

#ifdef __cplusplus
}
#endif
