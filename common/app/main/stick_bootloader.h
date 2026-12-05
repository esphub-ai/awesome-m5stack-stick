// SPDX-License-Identifier: MIT
#pragma once

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "eh_agent.h"

#if defined(BOARD_ID) && BOARD_ID == 24
/* Cardputer-Adv shares the awesome-m5stack-cardputer Esc-key recovery (TCA8418 keyboard). */
#include "cardputer_bootloader.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t eh_nvs_init(void);

/* Check the physical Bootloader recovery button at boot.
 * - M5Stack StickS3 (BOARD_ID == 26): hold KEY2 (right-side button, GPIO 12,
 *   active-low with internal pull-up) while powering on or clicking reset.
 * - M5Stack StickC-Plus / Plus2 (BOARD_ID == 4 / 5): hold BtnB (side button, GPIO 39,
 *   active-low with external pull-up).
 * - M5Stack Cardputer-Adv (BOARD_ID == 24, for projects that also target it): hold the
 *   top-left Esc key; see cardputer_bootloader.h (copied from awesome-m5stack-cardputer).
 * If held for ~50 ms, reboots immediately into EspHub Bootloader mode.
 */
static inline void stick_check_bootloader_button(void)
{
#if defined(BOARD_ID) && BOARD_ID == 24
    cardputer_check_bootloader_button();
#elif defined(BOARD_ID) && (BOARD_ID == 4 || BOARD_ID == 5 || BOARD_ID == 26)
#if BOARD_ID == 26
    const gpio_num_t btn_gpio = GPIO_NUM_12;
    const gpio_pullup_t pullup = GPIO_PULLUP_ENABLE;
#else
    const gpio_num_t btn_gpio = GPIO_NUM_39;
    const gpio_pullup_t pullup = GPIO_PULLUP_DISABLE;
#endif

    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << btn_gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = pullup,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&io) != ESP_OK) {
        return;
    }

    for (int i = 0; i < 5; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
        if (gpio_get_level(btn_gpio) != 0) {
            return;
        }
    }

    ESP_LOGW("stick_boot", "Bootloader key (GPIO %d) held at boot; entering EspHub bootloader", (int)btn_gpio);
    esp_err_t err = eh_nvs_init();
    if (err != ESP_OK) {
        ESP_LOGE("stick_boot", "eh_nvs_init failed: %s", esp_err_to_name(err));
        return;
    }
    err = eh_enter_bootloader();
    if (err != ESP_OK) {
        ESP_LOGE("stick_boot", "eh_enter_bootloader failed: %s", esp_err_to_name(err));
    }
#endif
}

#ifdef __cplusplus
}
#endif
