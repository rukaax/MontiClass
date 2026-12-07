/**
 * @file reporter.h
 * @brief 传感器数据的 HTTP / HTTPS 定时上报与 WebUI 配置。
 *
 * 默认 Base URL 之后追加 /reports；数据与心跳都携带完整有效传感器数据。
 * 配置文件放在 NVS 的 report_cfg 命名空间，键名与 Arduino 版一致。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_http_server.h"
#include "sensors.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    API_NOT_CONFIGURED = 0,
    API_PENDING = 1,
    API_REACHABLE = 2,
    API_UNREACHABLE = 3,
} ApiConnectivity;

typedef struct {
    bool has_data_upload;
    uint32_t last_data_upload_ms;
    bool has_heartbeat_upload;
    uint32_t last_heartbeat_upload_ms;
    ApiConnectivity api_connectivity;
} ReportUploadStatus;

void reporter_begin(void);
/** 主循环调用：到点后执行一次阻塞式上报。 */
void reporter_update(const SensorData *data);
ReportUploadStatus reporter_status(void);
const char *reporter_device_id(void);
/** 由网络模块通知 STA 是否已连上路由器（上报只在联网时进行）。 */
void reporter_set_link_up(bool up);

/** 挂载 /api/reporting 及其子路径到 80 端口服务器。 */
void reporter_register_routes(httpd_handle_t server);

#ifdef __cplusplus
}
#endif
