/**
 * @file main.c
 * @brief 程序入口：初始化顺序与主循环，与 Arduino 版 setup()/loop() 一一对应。
 *
 * 初始化顺序（与 README 的验收步骤一致）：
 *   1. 日志与蜂鸣器（低电平触发模块必须尽早拉高，避免上电误响）；
 *   2. NVS 阈值 -> OLED 开机画面 -> RTC；
 *   3. 舵机 / 风扇 / LED 进入安全初始状态；
 *   4. 上报模块、HTTPS API、Wi-Fi 与 WebUI；
 *   5. 旋钮与传感器（最后开始 MQ135 三分钟预热计时）。
 */
#include "ai_decision.h"
#include "app_util.h"
#include "buzzer.h"
#include "config_store.h"
#include "env_control.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "fan.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lighting.h"
#include "net_portal.h"
#include "oled_controller.h"
#include "reporter.h"
#include "rtc_clock.h"
#include "sensors.h"
#include "servo.h"
#include "system_log.h"

static void log_memory_banner(void) {
    uint32_t flash_size = 0;
    esp_flash_get_physical_size(NULL, &flash_size);
    const bool psram = esp_psram_is_initialized();
    const uint32_t psram_size = psram ? esp_psram_get_size() : 0;
    slog_printf("[MEM] flash=%uMB psram=%s psram_size=%uMB", (unsigned)(flash_size / (1024 * 1024)),
                psram ? "yes" : "no", (unsigned)(psram_size / (1024 * 1024)));
}

/** 把五类告警中参与蜂鸣器的三项编码成 bit mask（光照与人体不参与告警）。 */
static uint8_t buzzer_alert_mask(const EnvironmentStatus *status) {
    return (uint8_t)((status->airAlert ? 0x04 : 0x00) | (status->temperatureAlert ? 0x08 : 0x00) |
                     (status->humidityAlert ? 0x10 : 0x00));
}

void app_main(void) {
    esp_log_level_set("*", ESP_LOG_INFO);
    slog_init();
    slog_write("[boot] Classroom ESP32 monitor (ESP-IDF)");
    log_memory_banner();

    // NVS 必须最先初始化：蜂鸣器、MQTT 配置、阈值都要从 NVS 读取，
    // 之前 buzzer_init() 排在 config_store_init() 之前，nvs_open 失败导致
    // 每次开机都退回默认值（表现为"蜂鸣器开关保存不住"）。
    Thresholds thresholds;
    config_store_init(&thresholds);

    // 低电平触发蜂鸣器：初始化时读取已保存的启用状态。
    buzzer_init();

    // 先恢复阈值再初始化 OLED，第一张正式画面就使用上次保存的配置。
    oled_controller_begin();
    rtc_clock_begin();

    servo_init();
    fan_init();
    lighting_init();

    reporter_begin();
    ai_decision_begin();
    portal_begin();

    sensors_begin();

    vTaskDelay(pdMS_TO_TICKS(800));

    while (true) {
        // 第一步：只做采集与网络维护，不在这一阶段判断阈值。
        const bool light_sampled = sensors_update();
        fan_update();          // 每 500ms 用 TACH 脉冲换算一次转速
        rtc_tick();            // 每 1s 刷新一次 RTC 缓存（设备缺失时自动退避）
        portal_update();

        SensorData data;
        sensors_snapshot(&data);
        Thresholds current;
        config_store_get_thresholds(&current);

        // 第二步：用同一份传感器快照计算环境状态，显示、告警与执行器共享。
        const EnvironmentStatus status = env_evaluate(&data, &current);
        buzzer_update(buzzer_alert_mask(&status));

        // 第三步：自动策略在 env_control 内决定目标，驱动层再考虑手动覆盖。
        env_apply_automatic(&status, &data, &current, light_sampled);
        lighting_update();

        // 第四步：网络侧的两个消费者（NTP、上报）。
        const bool connected = portal_station_connected();
        reporter_set_link_up(connected);
        rtc_update_ntp(connected);
        reporter_update(&data);

        // 第五步：本地显示。配网/连接提示优先占用屏幕。
        OledUiStatus ui = {0};
        ui.show_network_screen = portal_showing_network_screen();
        ui.station_connected = connected;
        portal_station_ip(ui.ip_address, sizeof(ui.ip_address));
        oled_controller_update(&data, &status, &ui);

        vTaskDelay(pdMS_TO_TICKS(15));
    }
}
