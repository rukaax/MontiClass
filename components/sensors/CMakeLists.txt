idf_component_register(
    SRCS "adc_input.c" "aht10.c" "bmp280.c" "sensor_math.c" "sensors.c"
    INCLUDE_DIRS "include"
    REQUIRES app_core esp_adc esp_driver_gpio esp_driver_i2c esp_timer
)
