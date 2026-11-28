// SPDX-License-Identifier: MIT
#include "eh_agent.h"

extern "C" void fruit_machine_main(void);

extern "C" void app_main(void)
{
    ESP_ERROR_CHECK(eh_agent_start());
    fruit_machine_main();
}
