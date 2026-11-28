# Build StickS3 BLE Page Turner from immutable upstream source.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    include(FetchContent)
    FetchContent_Declare(ble_page_turner_src
        URL https://codeload.github.com/jayden-sudo/ble-page-turner/tar.gz/ddd3ed3edd4ba3de1774e27526279632bf2bffba
        URL_HASH SHA256=34d730f40337c00f3324549a4aba00476a586842e557b9b69d21031e4b72ea05
        PATCH_COMMAND git apply --no-index --whitespace=nowarn "${CMAKE_CURRENT_LIST_DIR}/esphub.patch")
    FetchContent_GetProperties(ble_page_turner_src)
    if(NOT ble_page_turner_src_POPULATED)
        FetchContent_Populate(ble_page_turner_src)
    endif()

    set(src "${ble_page_turner_src_SOURCE_DIR}")
    set(sources
        "${src}/main/main.c"
        "${src}/main/buttons.c"
        "${src}/main/ble_hid.c"
        "${src}/main/ui.c"
        "${src}/main/power.c"
        "${src}/components/m5pm1/m5pm1.c"
    )
    set_source_files_properties("${src}/main/main.c" PROPERTIES COMPILE_DEFINITIONS "app_main=ble_page_turner_main")
    set(includes
        "${src}/main"
        "${src}/components/m5pm1/include"
    )
endif()

idf_component_register(
    SRCS ${sources}
    PRIV_INCLUDE_DIRS ${includes}
    PRIV_REQUIRES bt esp_hid esp_lcd esp_driver_gpio esp_driver_ledc
        esp_driver_spi esp_driver_i2c esp_pm esp_timer nvs_flash
)
