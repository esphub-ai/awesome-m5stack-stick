# Build Nostalgic Fruit Machine for M5Stack StickS3 from immutable upstream source.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    include(FetchContent)
    FetchContent_Declare(fruit_machine_src
        URL https://codeload.github.com/oliverxing2025/nostalgic-fruit-machine/tar.gz/e18d28a816e7644e51481adc8844f911696a7cad
        URL_HASH SHA256=ca7a9ab5e8418b08267a2701a716f675fc6109b2f40dd279203d67167a0bd220
        PATCH_COMMAND git apply --no-index --whitespace=nowarn "${CMAKE_CURRENT_LIST_DIR}/esphub.patch")
    FetchContent_GetProperties(fruit_machine_src)
    if(NOT fruit_machine_src_POPULATED)
        FetchContent_Populate(fruit_machine_src)
    endif()

    set(fw "${fruit_machine_src_SOURCE_DIR}/firmware/sticks3")
    set(sources
        "${fw}/src/main.c"
        "${fw}/src/fruit_audio.c"
        "${fw}/src/fruit_game_config.c"
        "${fw}/src/fiery_dragon_image.c"
        "${fw}/src/fruit_header_image.c"
        "${fw}/src/fruit_controls_image.c"
        "${fw}/src/fruit_controls_pending_image.c"
        "${fw}/src/fruit_track_image.c"
        "${fw}/src/vibe_board.c"
        "${fw}/third_party/bmi270/bmi2.c"
        "${fw}/third_party/bmi270/bmi270.c"
    )
    set_source_files_properties("${fw}/src/main.c" PROPERTIES COMPILE_DEFINITIONS "app_main=fruit_machine_main")
    set(includes
        "${fw}/include"
        "${fw}/third_party/bmi270"
    )
endif()

idf_component_register(
    SRCS ${sources}
    PRIV_INCLUDE_DIRS ${includes}
    PRIV_REQUIRES driver esp_timer esp_lcd nvs_flash espressif__esp_codec_dev
        espressif__button lvgl__lvgl
)
