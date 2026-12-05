// SPDX-License-Identifier: MIT
// M5Stack StickS3 hardware: the 1.14" 135x240 ST7789P3 LCD with its PWM backlight,
// the M5PM1 power manager that switches the LCD rail, and the two buttons.
// Pins: docs.m5stack.com/en/core/StickS3 (PinMap) and M5GFX's StickS3 board data.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define BOARD_NAME "StickS3"

#define PIN_LCD_MOSI 39
#define PIN_LCD_SCK 40
#define PIN_LCD_DC 45 // "RS" in the docs
#define PIN_LCD_CS 41
#define PIN_LCD_RST 21
#define PIN_LCD_BL 38
#define PIN_I2C_SDA 47 // Internal bus: M5PM1 0x6E, BMI270 0x68, ES8311 0x18
#define PIN_I2C_SCL 48
#define PIN_KEY1 11 // Front button under the screen, active low
#define PIN_KEY2 12 // Side button, active low; held at power-on it enters EspHub Bootloader

// ST7789P3 panel RAM offsets and color inversion, from M5GFX (panel_st7789v2).
#define LCD_GAP_X 52
#define LCD_GAP_Y 40
#define LCD_PCLK_HZ (40 * 1000 * 1000)
// M5GFX drives the StickS3 backlight at 256 Hz.
#define LCD_BL_FREQ_HZ 256

// LCD power, backlight, buttons, the LCD and the LVGL display driver.
void led_board_init(void);
// Runs LVGL from its own task. Call after the screen is built.
void led_board_start_lvgl(void);
// duty is LED_BACKLIGHT_BITS wide (led_backlight_duty()).
void led_board_set_backlight(uint16_t duty);
bool led_board_key1_pressed(void);
bool led_board_key2_pressed(void);
