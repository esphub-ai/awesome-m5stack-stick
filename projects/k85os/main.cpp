// SPDX-License-Identifier: MIT
#include "eh_agent.h"
#include "stick_bootloader.h"

extern "C" void k85os_main(void);

extern "C" void app_main(void)
{
    stick_check_bootloader_button();
    ESP_ERROR_CHECK(eh_agent_start());
    k85os_main();
}
