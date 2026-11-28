# Build k85OS for M5Stack StickS3 from immutable upstream source.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    include(FetchContent)
    FetchContent_Declare(k85os_src
        URL https://codeload.github.com/kion85/k85OS/tar.gz/b54c796d396a7523d49b5d1590d29b67616a8f19
        URL_HASH SHA256=f364b2371f204fe8f3e771fdc489806a8e7d1c84d8440bdd6268492cd5c3e9f0
        PATCH_COMMAND git apply --no-index --whitespace=nowarn "${CMAKE_CURRENT_LIST_DIR}/esphub.patch")
    FetchContent_GetProperties(k85os_src)
    if(NOT k85os_src_POPULATED)
        FetchContent_Populate(k85os_src)
    endif()

    set(m "${k85os_src_SOURCE_DIR}/main")
    file(GLOB lua_srcs "${m}/lua/*.c")
    set(sources
        "${m}/k85os_idf.cpp"
        "${m}/core/config.cpp"
        "${m}/core/cursor.cpp"
        "${m}/core/theme.cpp"
        "${m}/core/input.cpp"
        "${m}/core/power.cpp"
        "${m}/core/battery.cpp"
        "${m}/core/sound.cpp"
        "${m}/core/log.cpp"
        "${m}/core/rtc_ntp.cpp"
        "${m}/core/device.cpp"
        "${m}/core/boot_screen.cpp"
        "${m}/apps/rec.cpp"
        "${m}/core/boot_request.cpp"
        "${m}/core/notifications.cpp"
        "${m}/core/profiles.cpp"
        "${m}/core/totp.cpp"
        "${m}/core/pwmgr.cpp"
        "${m}/core/fonts.cpp"
        "${m}/ui/common.cpp"
        "${m}/ui/menu.cpp"
        "${m}/ui/lock_screen.cpp"
        "${m}/ui/look.cpp"
        "${m}/ui/lock_fx.cpp"
        "${m}/ui/quick_settings.cpp"
        "${m}/ui/settings_menu.cpp"
        "${m}/ui/power_menu.cpp"
        "${m}/ui/list_menu.cpp"
        "${m}/ui/qr_wifi.cpp"
        "${m}/ui/text_input.cpp"
        "${m}/steps/step_counter.cpp"
        "${m}/system/system_info.cpp"
        "${m}/system/voice.cpp"
        "${m}/system/logs_screen.cpp"
        "${m}/net/wifi.cpp"
        "${m}/apps/store.cpp"
        "${m}/apps/tools_menu.cpp"
        "${m}/apps/usb_drive.cpp"
        "${m}/apps/backup.cpp"
        "${m}/apps/games_menu.cpp"
        "${m}/apps/tools/wifi_manager.cpp"
        "${m}/apps/tools/i2c_scanner.cpp"
        "${m}/apps/tools/gpio_control.cpp"
        "${m}/apps/tools/color_test.cpp"
        "${m}/apps/tools/calculator.cpp"
        "${m}/apps/tools/melodies.cpp"
        "${m}/apps/tools/air_mouse.cpp"
        "${m}/apps/tools/files.cpp"
        "${m}/apps/tools/music_player.cpp"
        "${m}/apps/tools/mp3_decode.cpp"
        "${m}/apps/tools/mic_test.cpp"
        "${m}/apps/tools/wifi_hotspot.cpp"
        "${m}/apps/tools/bt_scan.cpp"
        "${m}/apps/tools/terminal.cpp"
        "${m}/apps/tools/ir_remote.cpp"
        "${m}/apps/tools/task_manager.cpp"
        "${m}/apps/tools/json_interpreter.cpp"
        "${m}/apps/tools/json_view.cpp"
        "${m}/apps/clock_menu.cpp"
        "${m}/core/post_beep.cpp"
        "${m}/core/bios_theme.cpp"
        "${m}/core/boot_theme.cpp"
        "${m}/core/status_bar.cpp"
        "${m}/ui/status_bar_settings.cpp"
        "${m}/apps/wifi_menu.cpp"
        "${m}/core/lock_auth.cpp"
        "${m}/ui/lock_screen_settings.cpp"
        "${m}/net/app_repo.cpp"
        "${m}/apps/wifi_scanner.cpp"
        "${m}/apps/kstore.cpp"
        "${m}/apps/messenger.cpp"
        "${m}/apps/notes.cpp"
        "${m}/apps/apps_menu.cpp"
        "${m}/apps/router_menu.cpp"
        "${m}/net/firmware_flash.cpp"
        "${m}/net/router.cpp"
        "${m}/net/ssh_server.cpp"
        "${m}/net/ssh_client.cpp"
        "${m}/core/shell_commands.cpp"
        "${m}/core/heavy_lock.cpp"
        "${m}/apps/k85os_menu.cpp"
        "${m}/apps/linux_menu.cpp"
        "${m}/apps/bios_extras.cpp"
        "${m}/apps/bios_diag.cpp"
        "${m}/apps/bios_password.cpp"
        "${m}/apps/bios_system.cpp"
        "${m}/apps/test_mode.cpp"
        "${m}/net/ota.cpp"
        "${m}/apps/games/snake.cpp"
        "${m}/apps/games/tetris.cpp"
        "${m}/apps/games/game2048.cpp"
        "${m}/apps/games/race.cpp"
        "${m}/apps/games/reaction.cpp"
        "${m}/apps/games/flappy.cpp"
        "${m}/apps/games/pong.cpp"
        "${m}/apps/games/dash.cpp"
        "${m}/apps/games/memory_match.cpp"
        "${m}/apps/games/drone.cpp"
        "${m}/ble_hid/hid_dev.c"
        "${m}/ble_hid/hid_device_le_prf.c"
        "${m}/ble_hid/esp_hidd_prf_api.c"
        "${m}/ble_hid/air_mouse_ble.cpp"
        "${m}/apps/tools/lora_tool.cpp"
        "${m}/net/kiwisdr_client.cpp"
        "${m}/net/k85_mqtt.cpp"
        "${m}/apps/tools/web_radio.cpp"
        "${m}/apps/tools/browser.cpp"
        "${m}/core/setup_wizard.cpp"
        "${m}/core/cpu_freq.cpp"
        "${m}/apps/tools/web_terminal.cpp"
        "${m}/apps/tools/level.cpp"
        "${m}/apps/tools/ping.cpp"
        "${m}/apps/tools/totp_auth.cpp"
        "${m}/apps/tools/password_manager.cpp"
        "${m}/apps/tools/orientation.cpp"
        "${m}/apps/tools/mqtt_tool.cpp"
        "${m}/apps/tools/disk_cleanup.cpp"
        "${m}/apps/tools/services.cpp"
        "${m}/apps/tools/package_manager.cpp"
        "${m}/apps/tools/ftp_tool.cpp"
        "${m}/apps/tools/audio_tool.cpp"
        "${m}/apps/tools/sysmon_tool.cpp"
        "${m}/net/ota_verify.cpp"
        "${m}/net/ftp_server.cpp"
        "${m}/core/svc_cfg.cpp"
        "${m}/core/script_engine.cpp"
        "${m}/core/shell_ext.cpp"
        "${m}/core/screenshot.cpp"
        "${m}/core/line_edit.cpp"
        "${m}/core/cron.cpp"
        "${m}/core/fs_guard.cpp"
        "${m}/core/js_engine.cpp"
        "${m}/core/lang.cpp"
        "${m}/core/lang_tr.cpp"
        "${m}/core/clipboard.cpp"
        "${m}/core/headless.cpp"
        ${lua_srcs}
    )
    set_source_files_properties("${m}/k85os_idf.cpp" PROPERTIES COMPILE_DEFINITIONS "app_main=k85os_main")
    set_source_files_properties(
        "${m}/ble_hid/hid_dev.c"
        "${m}/ble_hid/hid_device_le_prf.c"
        "${m}/ble_hid/esp_hidd_prf_api.c"
        PROPERTIES COMPILE_OPTIONS "-Wno-unused-const-variable"
    )
    set_source_files_properties(${lua_srcs} PROPERTIES COMPILE_OPTIONS "-w" COMPILE_DEFINITIONS "LUAI_MAXCCALLS=60")
    set(includes
        "${m}"
        "${m}/lua"
        "${m}/core"
        "${m}/ui"
        "${m}/steps"
        "${m}/system"
        "${m}/net"
        "${m}/apps"
        "${m}/apps/games"
        "${m}/apps/tools"
        "${m}/ble_hid"
    )
endif()

idf_component_register(
    SRCS ${sources}
    PRIV_INCLUDE_DIRS ${includes}
    PRIV_REQUIRES
        eh_agent m5stack__m5unified m5stack__m5gfx joltwallet__littlefs
        espressif__qrcode espressif__mdns chmorgan__esp-libhelix-mp3
        espressif__esp_websocket_client espressif__esp_tinyusb
        fatfs sdmmc driver spi_flash bootloader_support efuse json esp_netif
        esp_driver_tsens esp_wifi nvs_flash esp_event esp_driver_i2c
        esp_driver_gpio bt esp_driver_rmt esp_https_ota esp_http_client
        esp_http_server app_update mbedtls esp_psram mqtt esp_timer lwip usb
        esp_pm esp_adc vfs
)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE LUA_32BITS)
    target_compile_options(${COMPONENT_LIB} PRIVATE
        -Wno-error=format-truncation
        -Wno-error=format-overflow
        -Wno-error=stringop-truncation
        -Wno-error=misleading-indentation
    )
endif()
