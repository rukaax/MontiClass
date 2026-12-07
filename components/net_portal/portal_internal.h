/**
 * @file portal_internal.h
 * @brief net_portal 组件内部共享的状态与 WebUI 路由注册。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app_util.h"
#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 扫描结果 JSON（"{\"networks\":[...],\"scanning\":false,\"error\":\"\"}"）。 */
void portal_scan_json(sbuf *out);
/** 发起一次异步扫描（WebUI 的“扫描附近热点”按钮）。 */
void portal_start_scan(void);
void portal_clear_credentials_and_reprovision(void);
bool portal_apply_wifi_credentials(const char *ssid, const char *password);
/** 注册配网页、阈值页、执行器页与系统信息页路由。 */
void web_register_routes(httpd_handle_t server);
/** 启动 80 端口的 HTTP 服务器并挂载全部路由（含上报接口）。 */
esp_err_t web_server_start(void);

#ifdef __cplusplus
}
#endif
