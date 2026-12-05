// SPDX-License-Identifier: MIT
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// LCD power, screen and buttons. Call first: the screen is cleared before the
// backlight comes on.
void led_web_hardware_init(void);
// Restores the saved settings, then starts the screen, the light and button task, the
// web server on port 80, the led command and EspHub messages. Needs eh_agent_start().
esp_err_t led_web_start(void);

#ifdef __cplusplus
}
#endif
