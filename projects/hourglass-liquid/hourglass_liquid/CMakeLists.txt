# Build VibeStick Hourglass Liquid for M5Stack StickS3 from immutable upstream source.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    include(FetchContent)
    FetchContent_Declare(hourglass_liquid_src
        URL https://codeload.github.com/oliverxing2025/VibeStick-Hourglass-Liquid/tar.gz/e88427af96057bceb8d1687d7bbeba97fe56ac03
        URL_HASH SHA256=64fe1b0a842e1d6762c292b2bc0eda71bbeb1a7ecedc4497f77e15b09677ab48
        PATCH_COMMAND git apply --no-index --whitespace=nowarn "${CMAKE_CURRENT_LIST_DIR}/esphub.patch")
    FetchContent_GetProperties(hourglass_liquid_src)
    if(NOT hourglass_liquid_src_POPULATED)
        FetchContent_Populate(hourglass_liquid_src)
    endif()

    set(fw "${hourglass_liquid_src_SOURCE_DIR}/firmware/sticks3")
    set(sources
        "${fw}/src/main.c"
        "${fw}/src/hourglass_physics.c"
        "${fw}/src/hourglass_chime.c"
        "${fw}/src/vibe_board.c"
        "${fw}/third_party/bmi270/bmi2.c"
        "${fw}/third_party/bmi270/bmi270.c"
    )
    set_source_files_properties("${fw}/src/main.c" PROPERTIES COMPILE_DEFINITIONS "app_main=hourglass_liquid_main")
    set(includes
        "${fw}/include"
        "${fw}/third_party/bmi270"
    )
endif()

idf_component_register(
    SRCS ${sources}
    PRIV_INCLUDE_DIRS ${includes}
    PRIV_REQUIRES app_update driver esp_timer esp_lcd espressif__esp_codec_dev
        espressif__button lvgl__lvgl
)
