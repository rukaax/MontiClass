#include "aht10.h"

#include <math.h>

#include "board_pins.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "i2c_bus.h"
#include "system_log.h"

static const char *kTag = "AHT10";

// AHT10 / AHT20 / AHT21 / AHT30 都在 0x38，但校准命令不同：
//   AHT10   : 0xE1 0x08 0x00
//   AHT2x/3x: 0xBE 0x08 0x00
// 触发测量与数据格式四者一致。
#define AHT_CMD_SOFT_RESET 0xBA
#define AHT_CMD_CALIBRATE_1X 0xE1
#define AHT_CMD_CALIBRATE_2X 0xBE
#define AHT_CMD_MEASURE 0xAC
#define AHT_STATUS_BUSY 0x80

#define AHT_POWER_ON_DELAY_MS 40U
#define AHT_RESET_DELAY_MS 20U
#define AHT_CALIBRATE_DELAY_MS 10U
#define AHT_MEASURE_DELAY_MS 80U
#define AHT_BUSY_RETRY_DELAY_MS 20U
#define AHT_TIMEOUT_MS 100
#define AHT_FAIL_LOG_INTERVAL_MS 5000U
#define AHT_REINIT_INTERVAL_MS 10000U

typedef enum { AHT_VARIANT_UNKNOWN = 0, AHT_VARIANT_1X, AHT_VARIANT_2X } AhtVariant;

static i2c_master_dev_handle_t s_device = NULL;
static bool s_ready = false;
static AhtVariant s_variant = AHT_VARIANT_UNKNOWN;
// 湿度字段位宽：0=未定，16 或 20。很多标称 AHT10 的模块实际是 16 位湿度。
static uint8_t s_humidity_bits = 0;
static uint32_t s_last_fail_log_ms = 0;
static uint32_t s_last_init_attempt_ms = 0;

static esp_err_t send_command(const uint8_t *command, size_t length) {
    return i2c_master_transmit(s_device, command, length, AHT_TIMEOUT_MS);
}

static void log_failure_throttled(const char *message, const uint8_t *raw) {
    const TickType_t ticks = xTaskGetTickCount();
    const uint32_t now = (uint32_t)(ticks * portTICK_PERIOD_MS);
    if (now - s_last_fail_log_ms < AHT_FAIL_LOG_INTERVAL_MS) {
        ESP_LOGD(kTag, "%s", message);
        return;
    }
    s_last_fail_log_ms = now;
    if (raw != NULL) {
        slog_printf("[AHT10] %s: status=0x%02X raw=%02X %02X %02X %02X %02X %02X", message, raw[0],
                    raw[0], raw[1], raw[2], raw[3], raw[4], raw[5]);
    } else {
        slog_printf("[AHT10] %s", message);
    }
}

static bool humidity_in_range(float value) {
    return isfinite(value) && value >= 0.0f && value <= 100.0f;
}

/** 触发一次转换并读回 6 字节；失败时由调用方重试。 */
static bool measure_once(float *temperature_c, float *humidity_percent, bool *humidity_ok) {
    const uint8_t measure[] = {AHT_CMD_MEASURE, 0x33, 0x00};
    if (send_command(measure, sizeof(measure)) != ESP_OK) {
        log_failure_throttled("measure command NACK", NULL);
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(AHT_MEASURE_DELAY_MS));

    uint8_t raw[6] = {0};
    if (i2c_master_receive(s_device, raw, sizeof(raw), AHT_TIMEOUT_MS) != ESP_OK) {
        log_failure_throttled("read failed", NULL);
        return false;
    }
    // 转换未完成时状态位仍在忙，等 20ms 再读一次即可。
    if ((raw[0] & AHT_STATUS_BUSY) != 0) {
        vTaskDelay(pdMS_TO_TICKS(AHT_BUSY_RETRY_DELAY_MS));
        if (i2c_master_receive(s_device, raw, sizeof(raw), AHT_TIMEOUT_MS) != ESP_OK ||
            (raw[0] & AHT_STATUS_BUSY) != 0) {
            log_failure_throttled("sensor still busy", raw);
            return false;
        }
    }

    // 全 0x00 / 全 0xFF 通常是器件未真正响应，不能当作有效读数。
    bool all_zero = true;
    bool all_ff = true;
    for (size_t i = 0; i < sizeof(raw); ++i) {
        if (raw[i] != 0x00) all_zero = false;
        if (raw[i] != 0xFF) all_ff = false;
    }
    if (all_zero || all_ff) {
        log_failure_throttled("invalid data pattern", raw);
        return false;
    }

    // 20 位湿度 + 20 位温度，共用第 3 字节的高/低半字节。
    const uint32_t humidity_raw =
        ((uint32_t)raw[1] << 16) | ((uint32_t)raw[2] << 8) | ((uint32_t)raw[3] >> 4);
    const uint32_t temperature_raw =
        (((uint32_t)raw[3] & 0x0F) << 16) | ((uint32_t)raw[4] << 8) | (uint32_t)raw[5];

    const float humidity20 = (float)humidity_raw * 100.0f / 1048576.0f;
    // 16 位湿度的模块：湿度只占前两个字节，第三字节的高半字节空闲。
    const float humidity16 =
        (float)(((uint32_t)raw[1] << 8) | (uint32_t)raw[2]) * 100.0f / 65536.0f;
    const float temperature = (float)temperature_raw * 200.0f / 1048576.0f - 50.0f;

    // 首次读到合法值时锁定湿度位宽；20 位解码越界就说明这颗是 16 位变体。
    float humidity = NAN;
    bool humidity_valid = false;
    if (s_humidity_bits == 20) {
        humidity = humidity20;
        humidity_valid = humidity_in_range(humidity20);
    } else if (s_humidity_bits == 16) {
        humidity = humidity16;
        humidity_valid = humidity_in_range(humidity16);
    } else if (humidity_in_range(humidity20)) {
        s_humidity_bits = 20;
        humidity = humidity20;
        humidity_valid = true;
    } else if (humidity_in_range(humidity16)) {
        s_humidity_bits = 16;
        humidity = humidity16;
        humidity_valid = true;
        slog_write("[AHT10] humidity field is 16-bit (AHT10-compatible clone), using 16-bit decode");
    }

    // 两项分别校验：温度正常、湿度异常时不应把温度一起丢掉。
    const bool temperature_valid =
        isfinite(temperature) && temperature >= -40.0f && temperature <= 85.0f;
    if (!temperature_valid) {
        log_failure_throttled("temperature out of range", raw);
        return false;
    }
    if (!humidity_valid) {
        log_failure_throttled("humidity out of range (humidity channel faulty?)", raw);
    }

    if (temperature_c != NULL) *temperature_c = temperature;
    if (humidity_percent != NULL) *humidity_percent = humidity_valid ? humidity : NAN;
    if (humidity_ok != NULL) *humidity_ok = humidity_valid;
    return true;
}

/**
 * 软复位 + 校准。
 *
 * 关键点：AHT 系列不支持"无命令的裸读"，早期实现开机直接 read 1 字节取状态，
 * 会 NACK 并导致初始化失败（表现为 0x38 能看到、却永远没有温湿度数据）。
 * 这里改为：复位 -> 依次尝试 0xBE / 0xE1 校准 -> 用一次真实测量验证。
 */
static bool configure_sensor(void) {
    const uint8_t reset = AHT_CMD_SOFT_RESET;
    // 个别批次不响应软复位，失败也无妨，继续校准。
    send_command(&reset, 1);
    vTaskDelay(pdMS_TO_TICKS(AHT_RESET_DELAY_MS));

    // 先按 AHT20/21/30 校准，再退回 AHT10。
    const uint8_t calibrate_2x[] = {AHT_CMD_CALIBRATE_2X, 0x08, 0x00};
    if (send_command(calibrate_2x, sizeof(calibrate_2x)) == ESP_OK) {
        s_variant = AHT_VARIANT_2X;
        vTaskDelay(pdMS_TO_TICKS(AHT_CALIBRATE_DELAY_MS));
        return true;
    }
    const uint8_t calibrate_1x[] = {AHT_CMD_CALIBRATE_1X, 0x08, 0x00};
    if (send_command(calibrate_1x, sizeof(calibrate_1x)) == ESP_OK) {
        s_variant = AHT_VARIANT_1X;
        vTaskDelay(pdMS_TO_TICKS(AHT_CALIBRATE_DELAY_MS));
        return true;
    }
    s_variant = AHT_VARIANT_UNKNOWN;
    return false;
}

/** 连续多次尝试：总线信号质量差时，单次读到坏数据很常见。 */
static bool measure_with_retry(float *temperature_c, float *humidity_percent, bool *humidity_ok) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (measure_once(temperature_c, humidity_percent, humidity_ok)) return true;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return false;
}

bool aht10_init(void) {
    i2c_master_bus_handle_t bus = app_i2c_bus0();
    if (bus == NULL) {
        slog_write("[AHT10] ERROR: I2C0 bus unavailable");
        return false;
    }
    if (s_device == NULL) {
        i2c_device_config_t device_config = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = kAht10Address,
            .scl_speed_hz = 100000,  // 标准速率；总线上有 OLED 提供的 4.7k 上拉
        };
        if (i2c_master_bus_add_device(bus, &device_config, &s_device) != ESP_OK) {
            slog_printf("[AHT10] ERROR: cannot register device 0x%02X", kAht10Address);
            s_device = NULL;
            return false;
        }
    }

    // 上电后需要 ≥40ms 才能接受命令。
    vTaskDelay(pdMS_TO_TICKS(AHT_POWER_ON_DELAY_MS));

    if (i2c_master_probe(bus, kAht10Address, AHT_TIMEOUT_MS) != ESP_OK) {
        slog_printf("[AHT10] no I2C ACK at 0x%02X on SDA=%d SCL=%d; check 3.3V/GND/SDA/SCL",
                    kAht10Address, kOledSda, kOledScl);
        return false;
    }

    if (!configure_sensor()) {
        ESP_LOGW(kTag, "calibration rejected (0xBE and 0xE1 both NACK)");
        return false;
    }

    // 用一次真实测量确认链路可用；读不到就不置 ready，避免上层拿到假数据。
    float temperature = NAN;
    float humidity = NAN;
    bool humidity_ok = false;
    if (!measure_with_retry(&temperature, &humidity, &humidity_ok)) {
        ESP_LOGW(kTag, "device ACKs but no valid measurement; will retry every 10s");
        return false;
    }

    s_ready = true;
    if (humidity_ok) {
        slog_printf("[AHT10] initialized addr=0x%02X model=%s hum=%ubit: %.1fC %.1f%%",
                    kAht10Address, s_variant == AHT_VARIANT_2X ? "AHT20/21/30" : "AHT10",
                    (unsigned)s_humidity_bits, (double)temperature, (double)humidity);
    } else {
        // 湿度通道异常时依旧进就绪态，只是上层只拿到温度。
        slog_printf("[AHT10] initialized addr=0x%02X model=%s: %.1fC, humidity INVALID "
                    "(channel faulty?) — temperature still usable",
                    kAht10Address, s_variant == AHT_VARIANT_2X ? "AHT20/21/30" : "AHT10",
                    (double)temperature);
    }
    return true;
}

bool aht10_read(float *temperature_c, float *humidity_percent, bool *humidity_ok) {
    // 上电时初始化失败（例如模块后插）时每 10s 重试，不影响主循环。
    if (!s_ready) {
        const TickType_t ticks = xTaskGetTickCount();
        const uint32_t now = (uint32_t)(ticks * portTICK_PERIOD_MS);
        if (s_device != NULL && now - s_last_init_attempt_ms >= AHT_REINIT_INTERVAL_MS) {
            s_last_init_attempt_ms = now;
            aht10_init();
        }
        return false;
    }
    return measure_with_retry(temperature_c, humidity_percent, humidity_ok);
}
