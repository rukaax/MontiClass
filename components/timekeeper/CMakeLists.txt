idf_component_register(
    SRCS "rtc_clock.c"
    INCLUDE_DIRS "include"
    REQUIRES app_core esp_driver_i2c
)
