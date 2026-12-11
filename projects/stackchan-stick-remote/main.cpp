// SPDX-License-Identifier: MIT
#include "driver/gpio.h"
#include "eh_agent.h"
#include "remote_app.hpp"
#include "stick_bootloader.h"

extern "C" void app_main(void) {
#if defined(BOARD_ID) && BOARD_ID == 5
    // M5StickC Plus2: latch the power supply (GPIO4 high) before anything slow, or the
    // stick switches off as soon as the power key is released.
    gpio_set_level(GPIO_NUM_4, 1);
    gpio_set_direction(GPIO_NUM_4, GPIO_MODE_OUTPUT);
#endif
    stick_check_bootloader_button();
    ESP_ERROR_CHECK(eh_agent_start());
    ESP_ERROR_CHECK(eh_manage_wifi());
    stackchan_remote_start();
}
