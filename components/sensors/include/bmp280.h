/**
 * @file bmp280.h
 * @brief BMP280 气压传感器（I2C，地址 0x76 或 0x77）。
 *
 * 与 OLED / AHT20 共用 I2C0（SDA=GPIO17 / SCL=GPIO18）。BMP280 与 AHT20 地址不冲突，
 * 因此换料时只需接线，不需要改引脚配置。驱动同时兼容 BME280（ID=0x60，湿度功能忽略）。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 探测并初始化（依次尝试 0x76 / 0x77）；未接模块时返回 false，不影响其它传感器。 */
bool bmp280_init(void);

/**
 * 读一次气压；成功返回 true。
 * @param temperature_c 可选，BMP280 自带温度（仅用于诊断，业务温度用 AHT20）
 * @param pressure_hpa  气压，单位 hPa，正常范围 300–1100
 */
bool bmp280_read(float *temperature_c, float *pressure_hpa);

bool bmp280_ready(void);
/** 实际探测到的 7 位地址（未就绪时为 0）。 */
uint8_t bmp280_address(void);

#ifdef __cplusplus
}
#endif
