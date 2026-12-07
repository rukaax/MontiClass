idf_component_register(
    SRCS "actuator_lock.c" "mcpwm_pwm.c" "lighting.c" "fan.c" "servo.c" "buzzer.c"
         "actuator_command.c"
    INCLUDE_DIRS "include" "."
    REQUIRES app_core esp_driver_ledc esp_driver_mcpwm esp_driver_gpio
)
