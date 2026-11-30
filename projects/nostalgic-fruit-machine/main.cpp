// SPDX-License-Identifier: MIT
#include "eh_agent.h"
#include "stick_bootloader.h"

extern "C" void fruit_machine_main(void);

extern "C" void app_main(void)
{
    stick_check_bootloader_button();
    ESP_ERROR_CHECK(eh_agent_start());
    ESP_ERROR_CHECK(eh_manage_wifi());
    fruit_machine_main();
}
