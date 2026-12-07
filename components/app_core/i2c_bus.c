#include "i2c_bus.h"

#include "board_pins.h"
#include "esp_log.h"

static const char *kTag = "I2C0";
static i2c_master_bus_handle_t s_bus = NULL;
static bool s_attempted = false;

i2c_master_bus_handle_t app_i2c_bus0(void) {
    if (s_bus != NULL || s_attempted) return s_bus;
    s_attempted = true;

    i2c_master_bus_config_t bus_config = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = kOledSda,  // GPIO17
        .scl_io_num = kOledScl,  // GPIO18
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        // Arduino 核心会打开内部上拉；这里保持一致，避免无板上电阻的模块浮空。
        .flags.enable_internal_pullup = true,
    };
    const esp_err_t result = i2c_new_master_bus(&bus_config, &s_bus);
    if (result != ESP_OK) {
        s_bus = NULL;
        ESP_LOGE(kTag, "cannot create bus SDA=%d SCL=%d: %s", kOledSda, kOledScl,
                 esp_err_to_name(result));
    }
    return s_bus;
}
