idf_component_register(
    SRCS "reporter.c"
    INCLUDE_DIRS "include"
    REQUIRES app_core sensors timekeeper actuators env_control espressif__mqtt espressif__cjson esp_http_server mbedtls
)
