#include "oled.h"

#include <math.h>

#include <stdio.h>
#include <string.h>

#include "board_pins.h"
#include "buzzer.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "i2c_bus.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "qrcode.h"
#include "system_log.h"
#include "u8g2.h"

#define OLED_I2C_PORT I2C_NUM_0
#define OLED_TRANSFER_BUFFER_SIZE 260

static u8g2_t s_oled;
static bool s_ready = false;
static i2c_master_bus_handle_t s_bus = NULL;
static i2c_master_dev_handle_t s_device = NULL;

// U8g2 的字节回调：把 START_TRANSFER..END_TRANSFER 之间的所有字节（含控制字节
// 0x00/0x40）攒进缓冲区，再一次性通过硬件 I2C 发出去，等价于 Arduino 版的
// u8x8_byte_arduino_hw_i2c。
static uint8_t s_transfer[OLED_TRANSFER_BUFFER_SIZE];
static size_t s_transfer_len = 0;

static void flush_transfer(void) {
    if (s_device == NULL || s_transfer_len == 0) return;
    const esp_err_t result = i2c_master_transmit(s_device, s_transfer, s_transfer_len, 100);
    if (result != ESP_OK) {
        ESP_LOGD("OLED", "i2c transmit failed: %s", esp_err_to_name(result));
    }
    s_transfer_len = 0;
}

static uint8_t oled_byte_cb(u8x8_t *u8x8, uint8_t msg, uint8_t arg_int, void *arg_ptr) {
    (void)u8x8;
    switch (msg) {
        case U8X8_MSG_CAD_INIT:
            return 1;
        case U8X8_MSG_CAD_START_TRANSFER:
            s_transfer_len = 0;
            return 1;
        case U8X8_MSG_CAD_SEND_DATA: {
            const uint8_t *bytes = (const uint8_t *)arg_ptr;
            for (uint8_t i = 0; i < arg_int; ++i) {
                if (s_transfer_len >= sizeof(s_transfer)) flush_transfer();
                s_transfer[s_transfer_len++] = bytes[i];
            }
            return 1;
        }
        case U8X8_MSG_CAD_END_TRANSFER:
            flush_transfer();
            return 1;
        case U8X8_MSG_BYTE_SET_DC:
            return 1;
        default:
            return 0;
    }
}

static uint8_t oled_gpio_delay_cb(u8x8_t *u8x8, uint8_t msg, uint8_t arg_int, void *arg_ptr) {
    (void)u8x8;
    (void)arg_ptr;
    switch (msg) {
        case U8X8_MSG_GPIO_AND_DELAY_INIT:
            return 1;
        case U8X8_MSG_DELAY_MILLI:
            vTaskDelay(pdMS_TO_TICKS(arg_int));
            return 1;
        case U8X8_MSG_DELAY_10MICRO:
            esp_rom_delay_us(arg_int * 10U);
            return 1;
        case U8X8_MSG_DELAY_100NANO:
            esp_rom_delay_us(1);
            return 1;
        case U8X8_MSG_DELAY_NANO:
            return 1;
        default:
            return 0;
    }
}

/** 把 U8g2 的 UTF-8 文案安全地交给 DrawUTF8（只依赖 u8g2 内部 UTF-8 解析）。 */
static void draw_utf8(int x, int y, const char *text) { u8g2_DrawUTF8(&s_oled, x, y, text); }

static void draw_qr_code(esp_qrcode_handle_t qr_code) {
    const int size = esp_qrcode_get_size(qr_code);
    // 配网 URL 很短，通常是 25x25 模块；每个模块 2x2 像素，左侧仍留有足够白边。
    const int module_pixels = 2;
    const int left = 8;
    const int top = 8;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            if (esp_qrcode_get_module(qr_code, x, y)) {
                u8g2_DrawBox(&s_oled, left + x * module_pixels, top + y * module_pixels,
                             module_pixels, module_pixels);
            }
        }
    }
}

/** 记录 OLED 总线诊断信息，便于在系统信息页定位接线问题。 */
static bool log_i2c_diagnostics(bool bus_ready) {
    slog_printf("[OLED][I2C] bus SDA=%d SCL=%d clock=100000Hz expected-7bit=0x%02X", kOledSda,
                kOledScl, kOledAddress);
    slog_printf("[OLED][I2C] Wire.begin=%s", bus_ready ? "OK" : "FAILED");
    if (!bus_ready) return false;

    uint8_t device_count = 0;
    bool target_found = false;
    for (uint8_t address = 0x01; address < 0x7F; ++address) {
        if (i2c_master_probe(s_bus, address, 20) != ESP_OK) continue;
        ++device_count;
        if (address == kOledAddress) target_found = true;
        slog_printf("[OLED][I2C] ACK address=0x%02X", address);
    }
    if (target_found) {
        slog_printf("[OLED][I2C] target 0x%02X responded; SSD1306 init will continue",
                    kOledAddress);
    } else {
        slog_printf("[OLED][I2C] target 0x%02X probe failed; check 3.3V/GND, SDA/SCL order, "
                    "pull-ups and GPIO numbers",
                    kOledAddress);
    }
    slog_printf("[OLED][I2C] scan complete: %u device(s)", (unsigned)device_count);
    return target_found;
}

void oled_init(void) {
    // I2C0 与 AHT10 共用（app_core/i2c_bus.c 负责创建），这里只注册 OLED 设备。
    s_bus = app_i2c_bus0();
    const bool bus_ready = s_bus != NULL;
    const bool target_found = bus_ready && log_i2c_diagnostics(true);

    if (target_found) {
        i2c_device_config_t device_config = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = kOledAddress,
            .scl_speed_hz = 100000,
        };
        if (i2c_master_bus_add_device(s_bus, &device_config, &s_device) != ESP_OK) {
            slog_write("[OLED] disabled: cannot register I2C device");
            buzzer_alarm_two_beep();
            return;
        }
    }

    // 全缓冲模式：先把整帧画进 1KB RAM，再一次性刷屏，避免撕裂。
    u8g2_Setup_ssd1306_i2c_128x64_noname_f(&s_oled, U8G2_R0, oled_byte_cb, oled_gpio_delay_cb);
    if (!target_found) {
        slog_write("[OLED] disabled: I2C target unavailable; firmware will continue without OLED");
        buzzer_alarm_two_beep();
        return;
    }

    u8g2_SetI2CAddress(&s_oled, kOledAddress << 1);  // U8g2 需要 8 位地址
    u8g2_InitDisplay(&s_oled);
    u8g2_SetPowerSave(&s_oled, 0);
    u8g2_ClearBuffer(&s_oled);
    u8g2_SendBuffer(&s_oled);
    s_ready = true;
}

bool oled_ready(void) { return s_ready; }

void oled_i2c_devices_json(sbuf *out) {
    if (out == NULL) return;
    sbuf_append(out, "[");
    bool first = true;
    if (s_bus != NULL) {
        for (uint8_t address = 0x08; address < 0x78; ++address) {
            if (i2c_master_probe(s_bus, address, 20) != ESP_OK) continue;
            if (!first) sbuf_append(out, ",");
            sbuf_appendf(out, "\"0x%02X (%s)\"", address,
                         address == kOledAddress ? "SSD1306 OLED" : "未知模块");
            first = false;
        }
    }
    sbuf_append(out, "]");
}

void draw_boot_screen(void) {
    if (!s_ready) return;
    u8g2_ClearBuffer(&s_oled);
    u8g2_SetFont(&s_oled, u8g2_font_wqy12_t_gb2312);
    draw_utf8(15, 24, "教室环境监测");
    u8g2_SetFont(&s_oled, u8g2_font_5x7_tf);
    u8g2_DrawStr(&s_oled, 12, 43, "OLED + EC11 + Sensors");
    u8g2_DrawStr(&s_oled, 12, 55, "MQ135 warming up...");
    u8g2_SendBuffer(&s_oled);
}

void draw_provisioning_screen(const char *ssid, const char *qr_payload) {
    if (!s_ready) return;
    u8g2_ClearBuffer(&s_oled);
    // 二维码回调直接写入同一个帧缓冲；生成失败时仍会显示文字配网说明。
    esp_qrcode_config_t config = ESP_QRCODE_CONFIG_DEFAULT();
    config.display_func = draw_qr_code;
    config.max_qrcode_version = 2;
    config.qrcode_ecc_level = ESP_QRCODE_ECC_LOW;
    esp_qrcode_generate(&config, qr_payload);

    u8g2_SetFont(&s_oled, u8g2_font_wqy12_t_gb2312);
    draw_utf8(62, 17, "WiFi配网");
    u8g2_SetFont(&s_oled, u8g2_font_5x7_tf);
    u8g2_DrawStr(&s_oled, 62, 31, "SSID:");
    u8g2_DrawStr(&s_oled, 62, 40, ssid);
    u8g2_SetFont(&s_oled, u8g2_font_wqy12_t_gb2312);
    draw_utf8(62, 52, "无密码");
    draw_utf8(62, 63, "热点持续开放");
    u8g2_SendBuffer(&s_oled);
}

void draw_network_connecting_screen(const char *ssid) {
    if (!s_ready) return;
    u8g2_ClearBuffer(&s_oled);
    u8g2_SetFont(&s_oled, u8g2_font_wqy12_t_gb2312);
    draw_utf8(8, 25, "正在连接 WiFi");
    u8g2_SetFont(&s_oled, u8g2_font_5x7_tf);
    u8g2_DrawStr(&s_oled, 8, 42, ssid);
    u8g2_DrawStr(&s_oled, 8, 56, "Please wait...");
    u8g2_SendBuffer(&s_oled);
}


// ---------------------------------------------------------------------------
// 轮播页面：顶部反白标题条 + 大号数值 + 底部页码方块（硬朗风格）
// ---------------------------------------------------------------------------

#define OLED_SCREEN_WIDTH 128
#define OLED_TITLE_HEIGHT 13
#define OLED_VALUE_BASELINE 52
#define OLED_DOTS_Y 56

enum {
    PAGE_TEMPERATURE = 0,
    PAGE_HUMIDITY,
    PAGE_LIGHT_INDOOR,
    PAGE_LIGHT_OUTDOOR,
    PAGE_AIR,
    PAGE_PRESSURE,
};

/** 顶部标题条：白底黑字（反白）。告警时右侧加一个实心方块。 */
static void draw_title_bar(const char *title, bool alert) {
    u8g2_SetDrawColor(&s_oled, 1);
    u8g2_DrawBox(&s_oled, 0, 0, OLED_SCREEN_WIDTH, OLED_TITLE_HEIGHT);
    u8g2_SetDrawColor(&s_oled, 0);
    u8g2_SetFont(&s_oled, u8g2_font_wqy12_t_gb2312);
    u8g2_DrawUTF8(&s_oled, 3, 11, title);
    if (alert) {
        // 反白条上的深色警示块，比小三角更“硬朗”。
        u8g2_DrawBox(&s_oled, 112, 4, 12, 6);
    }
    u8g2_SetDrawColor(&s_oled, 1);
}

/** 底部页码：实心方块=当前页，空心=其它页。 */
static void draw_page_dots(uint8_t page) {
    u8g2_SetDrawColor(&s_oled, 1);
    for (uint8_t i = 0; i < OLED_PAGE_COUNT; ++i) {
        const uint8_t x = (uint8_t)(3 + i * 9);
        if (i == page) {
            u8g2_DrawBox(&s_oled, x, OLED_DOTS_Y, 6, 6);
        } else {
            u8g2_DrawFrame(&s_oled, x, OLED_DOTS_Y, 5, 5);
        }
    }
    // 右侧留一段粗底线，收住画面。
    u8g2_DrawBox(&s_oled, 96, OLED_DOTS_Y + 5, 29, 2);
}

/** 大号数值：优先 38px，宽度不够时退到 32px；单位用 12px 中文/英文混排。 */
static void draw_big_value(const char *value, const char *unit) {
    const uint8_t *font = u8g2_font_logisoso38_tn;
    u8g2_SetFont(&s_oled, font);
    uint16_t value_width = u8g2_GetStrWidth(&s_oled, value);

    u8g2_SetFont(&s_oled, u8g2_font_wqy12_t_gb2312);
    const uint16_t unit_width = u8g2_GetStrWidth(&s_oled, unit);
    if ((uint16_t)(value_width + unit_width + 8) > OLED_SCREEN_WIDTH - 4) {
        font = u8g2_font_logisoso32_tn;
        u8g2_SetFont(&s_oled, font);
        value_width = u8g2_GetStrWidth(&s_oled, value);
    }

    const uint8_t unit_x = (uint8_t)(OLED_SCREEN_WIDTH - 4 - unit_width);
    const uint8_t value_x = (uint8_t)(unit_x - value_width - 2);
    // 量完单位宽度后字体仍是 wqy12，这里必须切回大字号再画数字。
    u8g2_SetFont(&s_oled, font);
    u8g2_DrawUTF8(&s_oled, value_x, OLED_VALUE_BASELINE, value);
    u8g2_SetFont(&s_oled, u8g2_font_wqy12_t_gb2312);
    u8g2_DrawUTF8(&s_oled, unit_x, OLED_VALUE_BASELINE, unit);
}

void oled_draw_page(uint8_t page_index, const SensorData *data, const EnvironmentStatus *status) {
    if (!s_ready || data == NULL || status == NULL) return;

    char value[16] = "--";
    const char *title = "";
    const char *unit = "";
    bool alert = false;

    switch (page_index % OLED_PAGE_COUNT) {
        case PAGE_TEMPERATURE:
            title = "温度";
            unit = "°C";
            alert = status->temperatureAlert;
            if (data->thValid && isfinite(data->temperatureC)) {
                snprintf(value, sizeof(value), "%.1f", (double)data->temperatureC);
            }
            break;
        case PAGE_HUMIDITY:
            title = "湿度";
            unit = "%";
            alert = status->humidityAlert;
            if (data->thValid && isfinite(data->humidityPercent)) {
                snprintf(value, sizeof(value), "%.0f", (double)data->humidityPercent);
            }
            break;
        case PAGE_LIGHT_INDOOR:
            title = "室内光照";
            unit = "%";
            alert = status->lightAlert;
            snprintf(value, sizeof(value), "%.0f", (double)data->light1Percent);
            break;
        case PAGE_LIGHT_OUTDOOR:
            title = "室外光照";
            unit = "%";
            alert = status->lightAlert;
            snprintf(value, sizeof(value), "%.0f", (double)data->light2Percent);
            break;
        case PAGE_AIR:
            title = "空气质量";
            unit = "AQI";
            alert = status->airAlert;
            if (data->mq135WarmedUp && !isnan(data->mq135AqiEstimate)) {
                snprintf(value, sizeof(value), "%.0f", (double)data->mq135AqiEstimate);
            }
            break;
        case PAGE_PRESSURE:
            title = "大气压";
            unit = "hPa";
            if (data->pressureValid && isfinite(data->pressureHpa)) {
                snprintf(value, sizeof(value), "%.0f", (double)data->pressureHpa);
            }
            break;
        default:
            break;
    }

    u8g2_ClearBuffer(&s_oled);
    u8g2_SetFont(&s_oled, u8g2_font_wqy12_t_gb2312);
    draw_title_bar(title, alert);
    draw_big_value(value, unit);
    draw_page_dots((uint8_t)(page_index % OLED_PAGE_COUNT));
    u8g2_SendBuffer(&s_oled);
}
