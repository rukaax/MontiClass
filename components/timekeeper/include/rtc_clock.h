/**
 * @file rtc_clock.h
 * @brief PCF8563T 实时时钟（独立 I2C 总线）与 NTP 校时。
 *
 * 所有对外时间都是上海时间（UTC+8）：RTC 寄存器里保存的就是本地时间，
 * NTP 同步后先把 UTC 时间换算成东八区再写回 RTC。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app_util.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t year;
    uint8_t month;
    uint8_t day;
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
} RtcDateTime;

void rtc_clock_begin(void);
/** 主循环调用：内部限速 1s 刷新时间缓存；RTC 不在线时回退到系统时间。 */
void rtc_tick(void);
/** 当天分钟数（RTC 缓存优先，缺失时用 NTP 系统时间）。 */
bool rtc_minute_of_day(uint16_t *minute_of_day);
bool rtc_read(RtcDateTime *value);
bool rtc_set(const RtcDateTime *value);
bool rtc_is_valid(void);
/** 返回 "YYYY-MM-DDTHH:MM:SS+08:00"，RTC 无效时输出空串。 */
void rtc_iso_string(char *output, size_t output_size);

bool rtc_set_ntp_server(const char *server);
const char *rtc_ntp_server(void);
/** 主循环调用：推进 NTP 同步状态机。 */
void rtc_update_ntp(bool network_connected);
bool rtc_ntp_pending(void);
/** 清除"已同步"状态，让主循环重新发起一次 NTP 校时（WebUI 的"立即校时"用）。 */
void rtc_request_ntp_sync(void);

/** 扫描 RTC 专用 I2C 总线，返回 JSON 地址数组。 */
void rtc_i2c_devices_json(sbuf *out);

#ifdef __cplusplus
}
#endif
