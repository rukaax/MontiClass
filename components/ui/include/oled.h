/**
 * @file oled.h
 * @brief SSD1306 128x64 OLED 的初始化与各页面绘制（基于 U8g2）。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app_util.h"
#include "env_control.h"
#include "sensors.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 上报状态的上报摘要，用于 OLED 网络信息页（与 reporter 模块解耦）。 */
typedef struct {
    bool has_data_upload;
    uint32_t last_data_upload_ms;
    bool has_heartbeat_upload;
    uint32_t last_heartbeat_upload_ms;
    // 0=未配置 1=待检测 2=连通 3=不通
    int api_connectivity;
} OledReportSummary;

void oled_init(void);
bool oled_ready(void);
/** 扫描 OLED 专用 I2C 总线，返回 JSON 地址数组。 */
void oled_i2c_devices_json(sbuf *out);

void draw_boot_screen(void);
/** 配网页面：左侧二维码、右侧热点名。 */
void draw_provisioning_screen(const char *ssid, const char *qr_payload);
void draw_network_connecting_screen(const char *ssid);
/**
 * 轮播页索引：0 温度 / 1 湿度 / 2 室内光照 / 3 室外光照 / 4 空气质量 / 5 气压。
 * 每页固定布局：顶部反白标题条 + 中间大号数字 + 底部页码方块。
 */
void oled_draw_page(uint8_t page_index, const SensorData *data, const EnvironmentStatus *status);
/** 轮播总页数（供控制器取模）。 */
#define OLED_PAGE_COUNT 6U

#ifdef __cplusplus
}
#endif
