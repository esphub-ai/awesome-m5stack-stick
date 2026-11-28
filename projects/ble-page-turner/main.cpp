// SPDX-License-Identifier: MIT
#include "eh_agent.h"

extern "C" void ble_page_turner_main(void);

extern "C" void app_main(void)
{
    ESP_ERROR_CHECK(eh_agent_start());
    ble_page_turner_main();
}
