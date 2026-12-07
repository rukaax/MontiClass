idf_component_register(
    SRCS "oled.c" "oled_controller.c"
    INCLUDE_DIRS "include"
    REQUIRES app_core sensors env_control u8g2 espressif__qrcode esp_driver_i2c esp_driver_gpio
)
