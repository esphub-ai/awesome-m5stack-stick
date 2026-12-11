idf_component_register(
    SRCS
        "hw_stick.cpp"
        "ble_central.cpp"
        "remote_app.cpp"
    INCLUDE_DIRS "."
    REQUIRES
        eh_agent
        bt
        driver
        esp_timer
        esp_driver_gpio
        esp_driver_ledc
        m5stack__m5gfx
        nvs_flash
)
