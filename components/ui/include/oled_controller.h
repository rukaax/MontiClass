/**
 * @file oled_controller.h
 * @brief OLED 轮播页面的节奏与渲染调度（无旋钮交互）。
 */
#pragma once

#include <stdbool.h>

#include "env_control.h"
#include "oled.h"
#include "sensors.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 由 main 汇总的网络状态，避免显示模块反向依赖网络模块。 */
typedef struct {
    bool show_network_screen;  // 配网或连接提示正在占用屏幕（由 net_portal 绘制）
    bool station_connected;
    char ip_address[20];
} OledUiStatus;

void oled_controller_begin(void);
/**
 * 轮播显示：无旋钮，按固定节奏自动翻页（温度 → 湿度 → 室内光照 → 室外光照 →
 * 空气质量 → 气压）。阈值编辑已全部移到 WebUI。
 */
void oled_controller_update(const SensorData *data, const EnvironmentStatus *status,
                            const OledUiStatus *ui);

#ifdef __cplusplus
}
#endif
