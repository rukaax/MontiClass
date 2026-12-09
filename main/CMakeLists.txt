idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES app_core sensors actuators env_control timekeeper ui net_portal reporter ai_decision
             spi_flash esp_psram heap
)
