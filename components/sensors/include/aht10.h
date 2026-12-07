/**
 * @file aht10.h
 * @brief AHT10 温湿度传感器（I2C，默认地址 0x38）。
 *
 * 与 OLED 共用 I2C0（SDA=GPIO17 / SCL=GPIO18），替换原来的 DHT11 单总线方案。
 * AHT10 一次转换约 75ms，这里用 vTaskDelay 等待：阻塞期间会主动让出 CPU，
 * 不影响 Wi-Fi 与 HTTP 任务，采样周期仍为 2s。
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 在共享 I2C0 总线上注册设备并做一次校准；返回是否成功探测到 0x38。 */
bool aht10_init(void);
/**
 * 触发一次测量并读取结果（内部等待 ~80ms，失败自动重试）。
 *
 * 温度与湿度分别校验：湿度通道异常（读数超出 0–100%）时仍返回 true，
 * 通过 *humidity_ok=false 告知调用方"这次只有温度有效"。
 */
bool aht10_read(float *temperature_c, float *humidity_percent, bool *humidity_ok);

#ifdef __cplusplus
}
#endif
