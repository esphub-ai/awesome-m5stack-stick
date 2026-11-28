# Build Candy Bricks for M5Stack StickS3 from immutable upstream source.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    include(FetchContent)
    FetchContent_Declare(candy_bricks_src
        URL https://codeload.github.com/oliverxing2025/candy-bricks/tar.gz/cc6efde67e27dec7c9a8c2ad6a8568169f81f8f8
        URL_HASH SHA256=15f1c9553d54d548b8087894a24cb15dd2e8ce2f33dce0d7aea20695c435f45f
        PATCH_COMMAND git apply --no-index --whitespace=nowarn "${CMAKE_CURRENT_LIST_DIR}/esphub.patch")
    FetchContent_GetProperties(candy_bricks_src)
    if(NOT candy_bricks_src_POPULATED)
        FetchContent_Populate(candy_bricks_src)
    endif()

    set(fw "${candy_bricks_src_SOURCE_DIR}/firmware/sticks3")
    set(sources
        "${fw}/src/main.cpp"
        "${fw}/src/BreakoutGame.cpp"
        "${fw}/src/GameRenderer.cpp"
        "${fw}/src/MotionController.cpp"
        "${fw}/src/GameAudio.cpp"
        "${fw}/src/vibe_board.c"
        "${fw}/third_party/bmi270/bmi2.c"
        "${fw}/third_party/bmi270/bmi270.c"
    )
    set_source_files_properties("${fw}/src/main.cpp" PROPERTIES COMPILE_DEFINITIONS "app_main=candy_bricks_main")
    set(includes
        "${fw}/include"
        "${fw}/third_party/bmi270"
    )
endif()

idf_component_register(
    SRCS ${sources}
    PRIV_INCLUDE_DIRS ${includes}
    PRIV_REQUIRES driver esp_timer esp_lcd app_update nvs_flash espressif__esp_codec_dev
        espressif__button lvgl__lvgl
)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_17)
endif()
