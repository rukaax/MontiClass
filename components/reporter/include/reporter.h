/**
 * @file reporter.h
 * @brief 环境数据与执行器状态的 MQTT 上报、指令下发与回执。
 *
 * 主题前缀 mc，用户名与 ClientID 均使用设备 ID：
 *   mc/{id}/report   环境数据（默认 10 s 一条）
 *   mc/{id}/actuator 执行器状态（变化即发）
 *   mc/{id}/online   在线状态（retained，1/0，0 同时作为遗嘱）
 *   mc/{id}/cmd      平台下发指令（订阅）
 *   mc/{id}/cmd_ack  指令回执
 *
 * 配置保存在 NVS 命名空间 mqtt_cfg（host / port / pass / interval_s）。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_http_server.h"
#include "sensors.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MQTT_TOPIC_PREFIX "mc"
#define MQTT_DEFAULT_PORT 1883
#define MQTT_DEFAULT_REPORT_SECONDS 10
#define MQTT_MAX_HOST_LENGTH 64
#define MQTT_MAX_TOPIC_LENGTH 64

typedef struct {
    bool configured;        // 已填 broker 地址
    bool online;            // MQTT 已连接
    bool link_up;           // Wi-Fi 已连接
    char broker[MQTT_MAX_HOST_LENGTH + 1];
    uint16_t port;
    uint32_t report_interval_s;
    bool has_publish;
    uint32_t last_publish_ms;
    uint32_t publish_count;
    char topic_report[MQTT_MAX_TOPIC_LENGTH];
    char topic_cmd[MQTT_MAX_TOPIC_LENGTH];
    char topic_ack[MQTT_MAX_TOPIC_LENGTH];
} MqttStatus;

void reporter_begin(void);
/** 主循环调用：到点发布 report；执行器状态变化时发布 actuator。 */
void reporter_update(const SensorData *data);
/** 由网络模块通知 STA 是否已连上路由器。 */
void reporter_set_link_up(bool up);
const char *reporter_device_id(void);
/** 设备 MQTT 密钥；仅供固件内部调用云端 AI 决策接口，不通过 WebUI 暴露。 */
const char *reporter_device_password(void);
MqttStatus reporter_status(void);

/** 挂载 /api/mqtt（GET 状态、POST 保存配置）、/api/mqtt/publish。 */
void reporter_register_routes(httpd_handle_t server);

#ifdef __cplusplus
}
#endif
