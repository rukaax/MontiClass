/**
 * @file sensors.h
 * @brief 两路 TEMT6000、MQ135、AHT20 温湿度、BMP280 气压与 LD2402 的采集接口。
 *
 * 行为与 Arduino 版 src/main.cpp 中的 SensorManager 一致：
 *   - 光敏 100ms 采样一次，为 LED 增量闭环提供及时反馈；
 *   - MQ135、AHT20 与 BMP280 每 2s 采样一次；
 *   - LD2402 每轮主循环读取，数字量不受温湿度转换时间限制；
 *   - MQ135 预热 180s，最后 60s 建立本次开机基线。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t light1Raw;          // 0..4095，方便验线与校准
    uint16_t light2Raw;
    uint16_t mq135Raw;
    uint16_t mq135MilliVolts;    // 经 ADC 校准后的 AO 近似电压
    uint16_t mq135BaselineRaw;   // 预热末段建立的本次开机空气基线
    float light1Percent;         // 0..100，数值越大越亮
    float light2Percent;
    float mq135AqiEstimate;      // 0..500 相对 AQI，未预热时为 NAN
    float temperatureC;          // NAN 表示从未读到有效 AHT10 数据
    float humidityPercent;
    float pressureHpa;           // 300..1100 hPa，NAN 表示未接 BMP280 或读数无效
    bool thValid;               // 本轮 AHT20/AHT10 是否读取成功
    bool pressureValid;         // 本轮 BMP280 是否读取成功
    bool mq135WarmedUp;
    bool presenceDetected;
} SensorData;

void sensors_begin(void);
/** 采集一轮；返回值表示本轮是否得到新的光照样本。 */
bool sensors_update(void);
/** 复制一份当前数据的只读快照（内部有互斥锁，可被 HTTP 任务调用）。 */
void sensors_snapshot(SensorData *out);

#ifdef __cplusplus
}
#endif
