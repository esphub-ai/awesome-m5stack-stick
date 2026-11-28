// SPDX-License-Identifier: MIT
#include "eh_agent.h"

extern "C" void hourglass_liquid_main(void);

extern "C" void app_main(void)
{
    ESP_ERROR_CHECK(eh_agent_start());
    hourglass_liquid_main();
}
