/**
 * @file config_store.h
 * @brief NVS 配置持久化：阈值、Wi-Fi 凭据、NTP 服务器、蜂鸣器开关。
 *
 * 命名空间与键名沿用 Arduino 版固件，因此从 PlatformIO 版本升级时已保存的
 * 阈值、Wi-Fi 和开关状态可以直接读取，无需重新配置。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "thresholds.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 初始化 NVS 并加载阈值；返回是否读到有效的已保存阈值。 */
bool config_store_init(Thresholds *thresholds);

/** 当前生效阈值（互斥锁保护的快照）。 */
void config_store_get_thresholds(Thresholds *out);
/** 保存到 NVS 并立即生效；返回是否写入成功。 */
bool config_store_apply_thresholds(const Thresholds *thresholds);

/** Wi-Fi 凭据。 */
bool config_store_load_wifi(char *ssid, size_t ssid_size, char *password, size_t password_size);
bool config_store_save_wifi(const char *ssid, const char *password);
void config_store_clear_wifi(void);

/** NTP 服务器地址。 */
void config_store_load_ntp(char *server, size_t size);
bool config_store_save_ntp(const char *server);

/** 蜂鸣器开关。 */
bool config_store_load_buzzer_enabled(void);
bool config_store_save_buzzer_enabled(bool enabled);

#ifdef __cplusplus
}
#endif
