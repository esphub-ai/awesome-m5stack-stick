// SPDX-License-Identifier: MIT
#include "eh_agent.h"

extern "C" void xiaozhi_main(void);

extern "C" void app_main(void)
{
    ESP_ERROR_CHECK(eh_agent_start());
    xiaozhi_main();
}
