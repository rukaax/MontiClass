#include "bmp280.h"

#include <math.h>

#include "board_pins.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "i2c_bus.h"
#include "system_log.h"

static const char *kTag = "BMP280";

#define BMP280_REG_ID 0xD0
#define BMP280_REG_CALIB 0x88
#define BMP280_REG_CTRL_MEAS 0xF4
#define BMP280_REG_CONFIG 0xF5
#define BMP280_REG_DATA 0xF7

#define BMP280_ID_BMP280 0x58
#define BMP280_ID_BME280 0x60

// 0xF5：t_sb=0.5ms(000) filter=x4(010) spi3w=0 → 0x08
#define BMP280_CONFIG_VALUE 0x08
// 0xF4：osrs_t=x2(010) osrs_p=x16(101) mode=normal(11) → 0x57
#define BMP280_CTRL_MEAS_VALUE 0x57

#define BMP280_TIMEOUT_MS 50
#define BMP280_PRESSURE_MIN_HPA 300.0f
#define BMP280_PRESSURE_MAX_HPA 1100.0f

static i2c_master_dev_handle_t s_device = NULL;
static uint8_t s_address = 0;
static bool s_ready = false;

// 出厂校准系数（Bosch 数据手册 0x88 起 24 字节）
static uint16_t s_dig_t1;
static int16_t s_dig_t2;
static int16_t s_dig_t3;
static uint16_t s_dig_p1;
static int16_t s_dig_p2;
static int16_t s_dig_p3;
static int16_t s_dig_p4;
static int16_t s_dig_p5;
static int16_t s_dig_p6;
static int16_t s_dig_p7;
static int16_t s_dig_p8;
static int16_t s_dig_p9;
static int32_t s_t_fine = 0;

static esp_err_t read_registers(uint8_t reg, uint8_t *buffer, size_t length) {
    if (s_device == NULL) return ESP_ERR_INVALID_STATE;
    if (i2c_master_transmit(s_device, &reg, 1, BMP280_TIMEOUT_MS) != ESP_OK) {
        return ESP_FAIL;
    }
    return i2c_master_receive(s_device, buffer, length, BMP280_TIMEOUT_MS);
}

static esp_err_t write_register(uint8_t reg, uint8_t value) {
    if (s_device == NULL) return ESP_ERR_INVALID_STATE;
    const uint8_t buffer[2] = {reg, value};
    return i2c_master_transmit(s_device, buffer, sizeof(buffer), BMP280_TIMEOUT_MS);
}

static int16_t to_int16(uint8_t lsb, uint8_t msb) {
    return (int16_t)((uint16_t)lsb | ((uint16_t)msb << 8));
}

/** 温度补偿：输出 0.01 °C，同时更新压力补偿所需的 t_fine。 */
static int32_t compensate_temperature(int32_t adc_temperature) {
    const int32_t var1 =
        ((((adc_temperature >> 3) - ((int32_t)s_dig_t1 << 1))) * ((int32_t)s_dig_t2)) >> 11;
    const int32_t delta = (adc_temperature >> 4) - (int32_t)s_dig_t1;
    const int32_t var2 = (((delta * delta) >> 12) * ((int32_t)s_dig_t3)) >> 14;
    s_t_fine = var1 + var2;
    return (s_t_fine * 5 + 128) >> 8;
}

/** 压力补偿：Bosch 数据手册的 64 位整数版本，输出 Pa * 256。 */
static uint32_t compensate_pressure(int32_t adc_pressure) {
    int64_t var1 = ((int64_t)s_t_fine) - 128000;
    int64_t var2 = var1 * var1 * (int64_t)s_dig_p6;
    var2 = var2 + ((var1 * (int64_t)s_dig_p5) << 17);
    var2 = var2 + (((int64_t)s_dig_p4) << 35);
    var1 = ((var1 * var1 * (int64_t)s_dig_p3) >> 8) + ((var1 * (int64_t)s_dig_p2) << 12);
    var1 = (((((int64_t)1) << 47) + var1)) * ((int64_t)s_dig_p1) >> 33;
    if (var1 == 0) return 0;  // 避免除零（校准数据异常时）

    int64_t p = 1048576 - adc_pressure;
    p = (((p << 31) - var2) * 3125) / var1;
    var1 = (((int64_t)s_dig_p9) * (p >> 13) * (p >> 13)) >> 25;
    var2 = (((int64_t)s_dig_p8) * p) >> 19;
    p = ((p + var1 + var2) >> 8) + (((int64_t)s_dig_p7) << 4);
    if (p < 0) return 0;
    return (uint32_t)p;
}

bool bmp280_init(void) {
    i2c_master_bus_handle_t bus = app_i2c_bus0();
    if (bus == NULL) {
        slog_write("[BMP280] ERROR: I2C0 bus unavailable");
        return false;
    }

    // SDO 接地是 0x76，接 VCC 是 0x77；两种都试。
    const uint8_t candidates[] = {0x76, 0x77};
    for (size_t i = 0; i < sizeof(candidates); ++i) {
        if (i2c_master_probe(bus, candidates[i], BMP280_TIMEOUT_MS) != ESP_OK) continue;
        i2c_device_config_t device_config = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = candidates[i],
            // BMP280 支持 400kHz；与 AHT/OLED 共线时保持 100kHz 更稳。
            .scl_speed_hz = 100000,
        };
        if (i2c_master_bus_add_device(bus, &device_config, &s_device) != ESP_OK) continue;
        s_address = candidates[i];
        break;
    }
    if (s_device == NULL) {
        slog_write("[BMP280] not found on 0x76/0x77; pressure will be unavailable");
        return false;
    }

    uint8_t chip_id = 0;
    if (read_registers(BMP280_REG_ID, &chip_id, 1) != ESP_OK ||
        (chip_id != BMP280_ID_BMP280 && chip_id != BMP280_ID_BME280)) {
        slog_printf("[BMP280] unexpected chip id 0x%02X at 0x%02X (expect 0x58/0x60)", chip_id,
                    s_address);
        i2c_master_bus_rm_device(s_device);
        s_device = NULL;
        s_address = 0;
        return false;
    }

    uint8_t calibration[24] = {0};
    if (read_registers(BMP280_REG_CALIB, calibration, sizeof(calibration)) != ESP_OK) {
        slog_write("[BMP280] ERROR: cannot read calibration block");
        i2c_master_bus_rm_device(s_device);
        s_device = NULL;
        s_address = 0;
        return false;
    }
    s_dig_t1 = (uint16_t)to_int16(calibration[0], calibration[1]);
    s_dig_t2 = to_int16(calibration[2], calibration[3]);
    s_dig_t3 = to_int16(calibration[4], calibration[5]);
    s_dig_p1 = (uint16_t)to_int16(calibration[6], calibration[7]);
    s_dig_p2 = to_int16(calibration[8], calibration[9]);
    s_dig_p3 = to_int16(calibration[10], calibration[11]);
    s_dig_p4 = to_int16(calibration[12], calibration[13]);
    s_dig_p5 = to_int16(calibration[14], calibration[15]);
    s_dig_p6 = to_int16(calibration[16], calibration[17]);
    s_dig_p7 = to_int16(calibration[18], calibration[19]);
    s_dig_p8 = to_int16(calibration[20], calibration[21]);
    s_dig_p9 = to_int16(calibration[22], calibration[23]);

    if (s_dig_t1 == 0 || s_dig_t1 == 0xFFFF || s_dig_p1 == 0 || s_dig_p1 == 0xFFFF) {
        slog_write("[BMP280] invalid calibration data");
        i2c_master_bus_rm_device(s_device);
        s_device = NULL;
        s_address = 0;
        return false;
    }

    write_register(BMP280_REG_CONFIG, BMP280_CONFIG_VALUE);
    if (write_register(BMP280_REG_CTRL_MEAS, BMP280_CTRL_MEAS_VALUE) != ESP_OK) {
        slog_write("[BMP280] ERROR: cannot start normal mode conversion");
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(10));  // 第一次转换

    s_ready = true;
    slog_printf("[BMP280] initialized addr=0x%02X chip=%s on I2C0 SDA=%d SCL=%d",
                s_address, chip_id == BMP280_ID_BME280 ? "BME280" : "BMP280", kOledSda, kOledScl);
    return true;
}

bool bmp280_read(float *temperature_c, float *pressure_hpa) {
    if (!s_ready) return false;

    uint8_t raw[6] = {0};
    if (read_registers(BMP280_REG_DATA, raw, sizeof(raw)) != ESP_OK) {
        ESP_LOGW(kTag, "burst read failed");
        return false;
    }

    // 20 位原始值：三个字节，右移 4 位（BMP280 低 4 位为 0）
    const int32_t adc_pressure = ((int32_t)raw[0] << 12) | ((int32_t)raw[1] << 4) |
                                 ((int32_t)raw[2] >> 4);
    const int32_t adc_temperature = ((int32_t)raw[3] << 12) | ((int32_t)raw[4] << 4) |
                                    ((int32_t)raw[5] >> 4);

    const int32_t temperature_centi = compensate_temperature(adc_temperature);
    const uint32_t pressure_q24_8 = compensate_pressure(adc_pressure);
    if (pressure_q24_8 == 0) {
        ESP_LOGW(kTag, "pressure compensation returned 0");
        return false;
    }

    const float hpa = (float)pressure_q24_8 / 256.0f / 100.0f;
    if (!isfinite(hpa) || hpa < BMP280_PRESSURE_MIN_HPA || hpa > BMP280_PRESSURE_MAX_HPA) {
        ESP_LOGW(kTag, "pressure out of range: %.1f hPa", (double)hpa);
        return false;
    }

    if (temperature_c != NULL) *temperature_c = (float)temperature_centi / 100.0f;
    if (pressure_hpa != NULL) *pressure_hpa = hpa;
    return true;
}

bool bmp280_ready(void) { return s_ready; }

uint8_t bmp280_address(void) { return s_address; }
