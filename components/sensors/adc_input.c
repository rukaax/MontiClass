#include "adc_input.h"

#include <stdlib.h>

#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"

#include "board_pins.h"

static const char *kTag = "ADC";

// 每个 12 位通道连读 8 次取平均，抑制电源纹波和瞬时噪声。
static const int kAdcSamples = 8;

typedef struct {
    int gpio;
    adc_unit_t unit;
    adc_channel_t channel;
} AdcPin;

// ESP32-S3：GPIO1..10 属于 ADC1，GPIO11..20 属于 ADC2。
static const AdcPin kPins[] = {
    {kLight1, ADC_UNIT_1, ADC_CHANNEL_6},  // GPIO7
    {kLight2, ADC_UNIT_1, ADC_CHANNEL_5},  // GPIO6
    {kMq135, ADC_UNIT_2, ADC_CHANNEL_4},   // GPIO15
};

static adc_oneshot_unit_handle_t s_unit1 = NULL;
static adc_oneshot_unit_handle_t s_unit2 = NULL;
static adc_cali_handle_t s_cali1 = NULL;
static adc_cali_handle_t s_cali2 = NULL;

static bool create_calibration(adc_unit_t unit, adc_cali_handle_t *out) {
    adc_cali_curve_fitting_config_t config = {
        .unit_id = unit,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    return adc_cali_create_scheme_curve_fitting(&config, out) == ESP_OK;
}

static adc_oneshot_unit_handle_t unit_handle(adc_unit_t unit) {
    return unit == ADC_UNIT_1 ? s_unit1 : s_unit2;
}

static adc_cali_handle_t cali_handle(adc_unit_t unit) {
    return unit == ADC_UNIT_1 ? s_cali1 : s_cali2;
}

static const AdcPin *find_pin(int gpio) {
    for (size_t i = 0; i < sizeof(kPins) / sizeof(kPins[0]); ++i) {
        if (kPins[i].gpio == gpio) return &kPins[i];
    }
    return NULL;
}

void adc_input_init(void) {
    for (size_t i = 0; i < sizeof(kPins) / sizeof(kPins[0]); ++i) {
        const AdcPin *pin = &kPins[i];
        adc_oneshot_unit_handle_t *slot = pin->unit == ADC_UNIT_1 ? &s_unit1 : &s_unit2;
        if (*slot == NULL) {
            adc_oneshot_unit_init_cfg_t unit_config = {
                .unit_id = pin->unit,
                .ulp_mode = ADC_ULP_MODE_DISABLE,
            };
            if (adc_oneshot_new_unit(&unit_config, slot) != ESP_OK) {
                ESP_LOGE(kTag, "unit %d init failed", (int)pin->unit);
                continue;
            }
            adc_cali_handle_t *cali = pin->unit == ADC_UNIT_1 ? &s_cali1 : &s_cali2;
            if (!create_calibration(pin->unit, cali)) {
                ESP_LOGW(kTag, "calibration unavailable on unit %d; using 3.3V scale", (int)pin->unit);
            }
        }
        adc_oneshot_chan_cfg_t channel_config = {
            .atten = ADC_ATTEN_DB_12,
            .bitwidth = ADC_BITWIDTH_12,
        };
        if (adc_oneshot_config_channel(*slot, pin->channel, &channel_config) != ESP_OK) {
            ESP_LOGE(kTag, "channel config failed for GPIO%d", pin->gpio);
        }
    }
    ESP_LOGI(kTag, "initialized light1=GPIO%d light2=GPIO%d mq135=GPIO%d (12bit, 11dB)",
             kLight1, kLight2, kMq135);
}

uint16_t adc_input_read_raw(int gpio) {
    const AdcPin *pin = find_pin(gpio);
    adc_oneshot_unit_handle_t unit = pin == NULL ? NULL : unit_handle(pin->unit);
    if (unit == NULL) return 0;
    uint32_t sum = 0;
    int value = 0;
    for (int i = 0; i < kAdcSamples; ++i) {
        if (adc_oneshot_read(unit, pin->channel, &value) == ESP_OK) sum += (uint32_t)value;
    }
    return (uint16_t)(sum / (uint32_t)kAdcSamples);
}

uint16_t adc_input_read_millivolts(int gpio) {
    const AdcPin *pin = find_pin(gpio);
    adc_oneshot_unit_handle_t unit = pin == NULL ? NULL : unit_handle(pin->unit);
    adc_cali_handle_t cali = pin == NULL ? NULL : cali_handle(pin->unit);
    if (unit == NULL) return 0;
    uint32_t sum = 0;
    int value = 0;
    for (int i = 0; i < kAdcSamples; ++i) {
        if (adc_oneshot_read(unit, pin->channel, &value) != ESP_OK) continue;
        if (cali != NULL) {
            int millivolts = 0;
            if (adc_cali_raw_to_voltage(cali, value, &millivolts) == ESP_OK) {
                sum += (uint32_t)millivolts;
                continue;
            }
        }
        // 没有校准方案时按 3.3V / 4095 线性换算。
        sum += (uint32_t)(value * 3300 / 4095);
    }
    return (uint16_t)(sum / (uint32_t)kAdcSamples);
}
