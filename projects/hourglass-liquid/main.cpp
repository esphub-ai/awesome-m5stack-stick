// SPDX-License-Identifier: MIT
#include "eh_agent.h"
#include "stick_bootloader.h"

extern "C" void hourglass_liquid_main(void);

extern "C" void app_main(void)
{
    stick_check_bootloader_button();
    ESP_ERROR_CHECK(eh_agent_start());
    ESP_ERROR_CHECK(eh_manage_wifi());
    hourglass_liquid_main();
}
