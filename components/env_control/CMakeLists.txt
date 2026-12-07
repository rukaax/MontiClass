idf_component_register(
    SRCS "env_control.c"
    INCLUDE_DIRS "include"
    REQUIRES app_core sensors actuators timekeeper
)
