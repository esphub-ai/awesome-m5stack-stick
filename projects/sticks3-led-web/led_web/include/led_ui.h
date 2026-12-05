// SPDX-License-Identifier: MIT
// The 135x240 portrait screen: a virtual lamp and the light settings. Hardware
// independent: the host simulation renders it.
#pragma once

#include "led_logic.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LED_UI_WIDTH 135
#define LED_UI_HEIGHT 240

typedef struct {
    led_settings_t settings;
    led_rgb_t live; // The color the lamp shows now
    char ip[16];    // Empty while Wi-Fi is not connected
} led_ui_status_t;

typedef void (*led_ui_reader_t)(led_ui_status_t *status);

// Builds the screen on the default LVGL display and refreshes it every 40 ms from read.
void led_ui_create(led_ui_reader_t read);

#ifdef __cplusplus
}
#endif
