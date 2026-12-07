idf_component_register(
    SRCS "app_util.c" "system_log.c" "config_store.c" "http_form.c" "i2c_bus.c" "gpio_service.c"
    INCLUDE_DIRS "include"
    REQUIRES nvs_flash esp_timer esp_http_server esp_driver_i2c esp_driver_gpio
)
