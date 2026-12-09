idf_component_register(
    SRCS "ai_decision.c"
    INCLUDE_DIRS "include"
    REQUIRES app_core sensors actuators timekeeper reporter ai_mode
             esp_http_client esp-tls espressif__cjson
)
