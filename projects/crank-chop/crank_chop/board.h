#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CANVAS_W 240
#define CANVAS_H 135

#define BOARD_KEY1_GPIO 11
#define BOARD_KEY2_GPIO 12

/* RGB565 pre-swapped for SPI ST7789 transmission. */
#define RGB565(r, g, b) \
    ((uint16_t)(__builtin_bswap16((((uint16_t)(r) & 0xF8U) << 8) | (((uint16_t)(g) & 0xFCU) << 3) | ((uint16_t)(b) >> 3))))

esp_err_t board_init(void);
i2c_master_bus_handle_t board_i2c_bus(void);
esp_err_t board_speaker_set_enabled(bool enabled);

/* 240x135 landscape RGB565 (byte-swapped) canvas. */
uint16_t *board_canvas(void);
void board_present(void);
void board_toggle_flip(void);
void board_set_backlight(uint8_t duty_0_255);

bool board_key1_pressed(void);
bool board_key2_pressed(void);

#ifdef __cplusplus
}
#endif
