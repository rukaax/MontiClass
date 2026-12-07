/**
 * @file i2c_bus.h
 * @brief 共享的 I2C 总线 0（SSD1306 OLED 与 AHT10 温湿度传感器共用）。
 *
 * 原 Arduino 版里 OLED 独占 GPIO17/18，DHT11 走单总线 GPIO16。换成 AHT10 后
 * 温湿度也变成 I2C 器件（默认地址 0x38），与 OLED（0x3C）地址不冲突，因此共用
 * 一条总线，不再额外占用 GPIO。
 */
#pragma once

#include "driver/i2c_master.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 返回 I2C0 的总线句柄（首次调用时创建）；创建失败返回 NULL。 */
i2c_master_bus_handle_t app_i2c_bus0(void);

#ifdef __cplusplus
}
#endif
