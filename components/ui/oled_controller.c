#include "oled_controller.h"

#include "app_util.h"
#include "oled.h"

// 每 3 秒切换一页；数据变化慢，400ms 重绘一次足够，避免频繁刷 I2C。
#define PAGE_INTERVAL_MS 3000U
#define REDRAW_INTERVAL_MS 400U

static uint8_t s_page = 0;
static uint32_t s_page_since_ms = 0;
static uint32_t s_last_draw_ms = 0;

void oled_controller_begin(void) {
    oled_init();
    draw_boot_screen();
    s_page = 0;
    s_page_since_ms = app_millis();
    s_last_draw_ms = 0;
}

void oled_controller_update(const SensorData *data, const EnvironmentStatus *status,
                            const OledUiStatus *ui) {
    if (data == NULL || status == NULL || ui == NULL) return;
    if (!oled_ready()) return;

    // 配网/连接提示由 net_portal 直接绘制，这里让出屏幕。
    if (ui->show_network_screen) return;

    const uint32_t now = app_millis();
    if (now - s_page_since_ms >= PAGE_INTERVAL_MS) {
        s_page = (uint8_t)((s_page + 1U) % OLED_PAGE_COUNT);
        s_page_since_ms = now;
        s_last_draw_ms = 0;  // 换页立即重绘
    }

    if (now - s_last_draw_ms >= REDRAW_INTERVAL_MS) {
        oled_draw_page(s_page, data, status);
        s_last_draw_ms = now;
    }
}
