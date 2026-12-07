#include "sensors.h"

#include <math.h>

#include "adc_input.h"
#include "app_util.h"
#include "board_pins.h"
#include "aht10.h"
#include "bmp280.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sensor_math.h"
#include "system_log.h"

static const char *kTag = "SENSOR";

// 光敏闭环需要较快采样，AHT10 和 MQ135 仍按较慢周期更新。
static const uint32_t kLightSampleIntervalMs = 100;
static const uint32_t kEnvironmentSampleIntervalMs = 2000;
// 每次冷启动至少等待 3 分钟再显示响应强度；最后 60 秒用于建立基线。
static const uint32_t kMq135WarmupMs = 180000;
static const uint32_t kMq135BaselineWindowMs = 60000;

static SensorData s_data;
static SemaphoreHandle_t s_mutex = NULL;

static uint32_t s_last_light_sample_ms = 0;
static uint32_t s_last_sample_ms = 0;
static uint32_t s_mq135_started_ms = 0;
static uint32_t s_mq135_baseline_sum = 0;
static uint16_t s_mq135_baseline_samples = 0;
static bool s_light_sampled_once = false;
static bool s_sampled_once = false;

static void publish(const SensorData *snapshot) {
    if (s_mutex != NULL) xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_data = *snapshot;
    if (s_mutex != NULL) xSemaphoreGive(s_mutex);
}

void sensors_begin(void) {
    if (s_mutex == NULL) s_mutex = xSemaphoreCreateMutex();

    adc_input_init();

    gpio_config_t presence = {
        .pin_bit_mask = 1ULL << kLd2402,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&presence);

    const bool aht_ready = aht10_init();
    const bool bmp_ready = bmp280_init();

    s_mq135_started_ms = app_millis();
    s_mq135_baseline_sum = 0;
    s_mq135_baseline_samples = 0;

    SensorData initial = {0};
    initial.mq135AqiEstimate = NAN;
    initial.temperatureC = NAN;
    initial.humidityPercent = NAN;
    initial.pressureHpa = NAN;
    initial.pressureValid = false;
    publish(&initial);

    slog_printf("[sensor] initialized: light1=GPIO%d light2=GPIO%d MQ135=GPIO%d AHT=0x%02X(%s) "
                "BMP280=0x%02X(%s) LD2402=GPIO%d",
                kLight1, kLight2, kMq135, kAht10Address, aht_ready ? "ok" : "missing",
                bmp_ready ? bmp280_address() : 0x76, bmp_ready ? "ok" : "absent", kLd2402);
    slog_printf("[sensor] MQ135 warming up for %us; raw ADC/mV remain available for checks",
                (unsigned)(kMq135WarmupMs / 1000));
}

bool sensors_update(void) {
    const uint32_t now = app_millis();
    SensorData data = s_data;

    // LD2402 是数字量且不受温湿度采样周期限制，每轮都读取。
    data.presenceDetected = gpio_get_level(kLd2402) != 0;

    bool light_sampled = false;
    if (!s_light_sampled_once || now - s_last_light_sample_ms >= kLightSampleIntervalMs) {
        s_light_sampled_once = true;
        s_last_light_sample_ms = now;
        data.light1Raw = adc_input_read_raw(kLight1);
        data.light2Raw = adc_input_read_raw(kLight2);
        data.light1Percent = light_percent_from_raw(data.light1Raw, LIGHT1_DARK_IS_HIGH);
        data.light2Percent = light_percent_from_raw(data.light2Raw, LIGHT2_DARK_IS_HIGH);
        light_sampled = true;
    }

    // AHT10 单次转换约 80ms，与 MQ135 一起每 2 秒更新一次。
    if (s_sampled_once && now - s_last_sample_ms < kEnvironmentSampleIntervalMs) {
        publish(&data);
        return light_sampled;
    }
    s_sampled_once = true;
    s_last_sample_ms = now;

    data.mq135Raw = adc_input_read_raw(kMq135);
    data.mq135MilliVolts = adc_input_read_millivolts(kMq135);

    // MQ135 预热共 3 分钟，只在最后 60 秒累计空气基线。
    const uint32_t elapsed_ms = now - s_mq135_started_ms;
    if (elapsed_ms >= kMq135WarmupMs - kMq135BaselineWindowMs && elapsed_ms < kMq135WarmupMs) {
        s_mq135_baseline_sum += data.mq135Raw;
        ++s_mq135_baseline_samples;
    }

    const bool was_warmed_up = data.mq135WarmedUp;
    data.mq135WarmedUp = elapsed_ms >= kMq135WarmupMs;
    if (data.mq135WarmedUp && !was_warmed_up) {
        // 极端情况下预热窗口没有样本，用当前值兜底，避免除以 0。
        data.mq135BaselineRaw =
            s_mq135_baseline_samples == 0
                ? data.mq135Raw
                : (uint16_t)(s_mq135_baseline_sum / s_mq135_baseline_samples);
        slog_printf("[sensor] MQ135 warmup complete; baseline ADC=%u", data.mq135BaselineRaw);
    }
    if (data.mq135WarmedUp) {
        data.mq135AqiEstimate = relative_aqi_from_raw(data.mq135Raw, data.mq135BaselineRaw);
    }

    // 温湿度来自同一次 AHT10 转换：温度决定 thValid，湿度单独校验（异常时置 NaN）。
    float temperature = NAN;
    float humidity = NAN;
    bool humidity_ok = false;
    data.thValid = aht10_read(&temperature, &humidity, &humidity_ok);
    if (data.thValid) {
        data.temperatureC = temperature;
        data.humidityPercent = humidity_ok ? humidity : NAN;
    } else {
        ESP_LOGD(kTag, "AHT10 read failed");
    }

    // 气压独立采集：模块缺失时保持 NAN，不影响温湿度与其它逻辑。
    if (bmp280_ready()) {
        float pressure = NAN;
        float bmp_temperature = NAN;
        if (bmp280_read(&bmp_temperature, &pressure)) {
            data.pressureHpa = pressure;
            data.pressureValid = true;
        } else {
            data.pressureValid = false;
        }
    }

    publish(&data);
    return light_sampled;
}

void sensors_snapshot(SensorData *out) {
    if (out == NULL) return;
    if (s_mutex != NULL) xSemaphoreTake(s_mutex, portMAX_DELAY);
    *out = s_data;
    if (s_mutex != NULL) xSemaphoreGive(s_mutex);
}
