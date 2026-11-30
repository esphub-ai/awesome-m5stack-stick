idf_component_register(
    SRCS
        "crank_chop_app.c"
        "board.c"
        "chain_encoder.c"
        "sfx.c"
        "game.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES
        driver
        esp_lcd
        esp_timer
        esp_hw_support
        nvs_flash
        espressif__esp_codec_dev
)
