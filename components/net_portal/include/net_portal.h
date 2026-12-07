/**
 * @file net_portal.h
 * @brief Wi-Fi 配网热点、Captive DNS、连接状态机与 WebUI（80 端口）。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void portal_begin(void);
/** 主循环调用：维护 DNS、扫描结果、连接超时与热点看门狗。 */
void portal_update(void);

bool portal_station_connected(void);
/** STA 侧 IPv4 文本；未连接返回空串。 */
void portal_station_ip(char *output, size_t output_size);
/** STA 侧 IPv4（网络字节序）；未连接返回 0。 */
uint32_t portal_station_ip_value(void);
bool portal_is_provisioning(void);
const char *portal_ap_ssid(void);
/** 配网或连接中时返回 true，主循环不应覆盖 OLED 提示页。 */
bool portal_showing_network_screen(void);
/** 刚连上路由器时只返回一次 true。 */
bool portal_take_connection_succeeded(void);

#ifdef __cplusplus
}
#endif
