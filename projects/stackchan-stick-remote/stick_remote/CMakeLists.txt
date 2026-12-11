set(srcs "hw_common.cpp" "ble_central.cpp" "remote_app.cpp")
set(reqs eh_agent bt driver esp_timer esp_driver_gpio m5stack__m5gfx nvs_flash)
if(IDF_TARGET STREQUAL "esp32s3")
    # M5StickS3: BMI270, ES8311 speaker and M5PM1 through M5Unified
    list(APPEND srcs "hw_sticks3.cpp")
    list(APPEND reqs m5stack__m5unified)
else()
    # M5StickC Plus / Plus2: MPU6886, buzzer, AXP192 or GPIO power latch, Mini JoyC HAT
    list(APPEND srcs "hw_esp32.cpp")
    list(APPEND reqs esp_driver_ledc esp_adc)
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "."
    REQUIRES ${reqs}
)
