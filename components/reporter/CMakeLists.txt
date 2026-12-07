idf_component_register(
    SRCS "reporter.c"
    INCLUDE_DIRS "include"
    REQUIRES app_core sensors timekeeper esp_http_client esp_http_server mbedtls esp-tls
)
