/**
 * @file sensor_math.h
 * @brief 光敏百分比与 MQ135 相对 AQI 的换算（纯函数，便于单独验证）。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// TEMT6000 是光电流型环境光传感器：越亮输出电压越高，ADC 越大表示越亮，
// 因此这里必须是 false。若换回"越暗电压越高"的光敏电阻模块，改回 true 即可。
#define LIGHT1_DARK_IS_HIGH false
#define LIGHT2_DARK_IS_HIGH false

/** ADC 原始值 -> 0..100 相对亮度。 */
float light_percent_from_raw(uint16_t raw, bool dark_is_high);

/** 当前 ADC 相对开机基线的变化 -> 0..500 相对 AQI；基线为 0 时返回 NAN。 */
float relative_aqi_from_raw(uint16_t raw, uint16_t baseline_raw);

#ifdef __cplusplus
}
#endif
