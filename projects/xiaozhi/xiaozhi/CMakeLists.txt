# Build XiaoZhi AI Assistant for M5Stack StickS3 from immutable upstream source (last ESP-IDF 5.5 commit).
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    include(FetchContent)
    FetchContent_Declare(xiaozhi_src
        URL https://codeload.github.com/78/xiaozhi-esp32/tar.gz/2b8e1f34b0b6288a1f6de1cacd4d42626914ee72
        URL_HASH SHA256=2f7e23f6ccbbaa9984546d81375003a5fe1f5d8d41881643eec9c4c8feb8facc
        PATCH_COMMAND git apply --no-index --whitespace=nowarn "${CMAKE_CURRENT_LIST_DIR}/esphub.patch")
    FetchContent_GetProperties(xiaozhi_src)
    if(NOT xiaozhi_src_POPULATED)
        FetchContent_Populate(xiaozhi_src)
    endif()

    set(demo "${xiaozhi_src_SOURCE_DIR}/main")
    set(BOARD_TYPE "m5stack-stick-s3")
    set(BOARD_NAME "m5stack-stick-s3")
    set(BUILTIN_TEXT_FONT font_puhui_basic_16_4)
    set(BUILTIN_ICON_FONT font_awesome_16_4)

    if(CONFIG_LANGUAGE_ZH_TW)
        set(LANG_DIR "zh-TW")
    elseif(CONFIG_LANGUAGE_EN_US)
        set(LANG_DIR "en-US")
    elseif(CONFIG_LANGUAGE_JA_JP)
        set(LANG_DIR "ja-JP")
    else()
        set(LANG_DIR "zh-CN")
    endif()

    set(LANG_HEADER "${demo}/assets/lang_config.h")
    execute_process(
        COMMAND python3 "${xiaozhi_src_SOURCE_DIR}/scripts/gen_lang.py"
                --language "${LANG_DIR}"
                --output "${LANG_HEADER}"
        RESULT_VARIABLE gen_lang_result
    )
    if(NOT gen_lang_result EQUAL 0)
        message(FATAL_ERROR "Failed to generate ${LANG_HEADER} for ${LANG_DIR}")
    endif()

    file(GLOB lang_sounds "${demo}/assets/locales/${LANG_DIR}/*.ogg")
    if(NOT LANG_DIR STREQUAL "en-US")
        file(GLOB en_us_sounds "${demo}/assets/locales/en-US/*.ogg")
        set(existing_names "")
        foreach(sound_file ${lang_sounds})
            get_filename_component(filename ${sound_file} NAME)
            list(APPEND existing_names ${filename})
        endforeach()
        foreach(en_sound ${en_us_sounds})
            get_filename_component(filename ${en_sound} NAME)
            if(NOT ${filename} IN_LIST existing_names)
                list(APPEND lang_sounds ${en_sound})
            endif()
        endforeach()
    endif()
    file(GLOB common_sounds "${demo}/assets/common/*.ogg")
    file(GLOB board_sources
        "${demo}/boards/${BOARD_TYPE}/*.cc"
        "${demo}/boards/${BOARD_TYPE}/*.c"
    )

    set(sources
        "${demo}/audio/audio_codec.cc"
        "${demo}/audio/audio_debugger.cc"
        "${demo}/audio/audio_service.cc"
        "${demo}/audio/demuxer/ogg_demuxer.cc"
        "${demo}/audio/codecs/no_audio_codec.cc"
        "${demo}/audio/codecs/es8311_audio_codec.cc"
        "${demo}/audio/codecs/dummy_audio_codec.cc"
        "${demo}/audio/engines/afe_audio_engine.cc"
        "${demo}/audio/wake_words/custom_wake_word.cc"
        "${demo}/audio/wake_words/wake_word_audio_cache.cc"
        "${demo}/display/display.cc"
        "${demo}/display/lcd_display.cc"
        "${demo}/display/oled_display.cc"
        "${demo}/display/emote_display.cc"
        "${demo}/display/lvgl_display/lvgl_display.cc"
        "${demo}/display/lvgl_display/emoji_collection.cc"
        "${demo}/display/lvgl_display/lvgl_theme.cc"
        "${demo}/display/lvgl_display/lvgl_font.cc"
        "${demo}/display/lvgl_display/lvgl_image.cc"
        "${demo}/display/lvgl_display/gif/lvgl_gif.cc"
        "${demo}/display/lvgl_display/gif/gifdec.c"
        "${demo}/display/lvgl_display/jpg/image_to_jpeg.cpp"
        "${demo}/display/lvgl_display/jpg/jpeg_to_image.c"
        "${demo}/protocols/protocol.cc"
        "${demo}/protocols/mqtt_protocol.cc"
        "${demo}/protocols/websocket_protocol.cc"
        "${demo}/mcp_server.cc"
        "${demo}/system_info.cc"
        "${demo}/application.cc"
        "${demo}/ota.cc"
        "${demo}/settings.cc"
        "${demo}/device_state_machine.cc"
        "${demo}/assets.cc"
        "${demo}/main.cc"
        "${demo}/boards/common/board.cc"
        "${demo}/boards/common/wifi_board.cc"
        "${demo}/boards/common/afsk_demod.cc"
        "${demo}/boards/common/backlight.cc"
        "${demo}/boards/common/button.cc"
        "${demo}/boards/common/i2c_device.cc"
        "${demo}/boards/common/power_save_timer.cc"
        "${demo}/boards/common/press_to_talk_mcp_tool.cc"
        "${demo}/boards/common/sleep_timer.cc"
        ${board_sources}
    )

    set_source_files_properties("${demo}/main.cc" PROPERTIES COMPILE_DEFINITIONS "app_main=xiaozhi_main")
    set(includes
        "${demo}"
        "${demo}/display"
        "${demo}/display/lvgl_display"
        "${demo}/display/lvgl_display/jpg"
        "${demo}/audio"
        "${demo}/audio/demuxer"
        "${demo}/protocols"
        "${demo}/boards/common"
        "${demo}/boards/${BOARD_TYPE}"
    )
endif()

idf_component_register(
    SRCS ${sources}
    EMBED_FILES ${lang_sounds} ${common_sounds}
    PRIV_INCLUDE_DIRS ${includes}
    PRIV_REQUIRES
        eh_agent driver esp_wifi esp_netif esp_event esp_http_client esp_http_server
        esp-tls esp_timer esp_lcd esp_psram esp_pm esp_partition esp_app_format
        app_update efuse mbedtls json nvs_flash spi_flash pthread
        esp_driver_gpio esp_driver_uart esp_driver_spi esp_driver_i2c
        esp_driver_i2s esp_driver_ledc esp_driver_jpeg esp_driver_ppa
    WHOLE_ARCHIVE
)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_definitions(${COMPONENT_LIB}
        PRIVATE BOARD_TYPE=\"${BOARD_TYPE}\" BOARD_NAME=\"${BOARD_NAME}\"
        PRIVATE BUILTIN_TEXT_FONT=${BUILTIN_TEXT_FONT} BUILTIN_ICON_FONT=${BUILTIN_ICON_FONT})
    target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-missing-field-initializers)
endif()
