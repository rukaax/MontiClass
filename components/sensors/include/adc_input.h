/**
 * @file adc_input.h
 * @brief ESP-IDF ADC oneshot 封装：把 GPIO 号映射到 ADC 单元/通道并复用校准句柄。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void adc_input_init(void);
/** 读取 8 次取平均的原始值（0..4095）。 */
uint16_t adc_input_read_raw(int gpio);
/** 读取 8 次取平均的校准电压（mV）。 */
uint16_t adc_input_read_millivolts(int gpio);

#ifdef __cplusplus
}
#endif
