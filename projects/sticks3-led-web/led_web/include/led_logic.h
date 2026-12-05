// SPDX-License-Identifier: MIT
// Hardware-independent part of StickS3 LED Web: light effects, the button state
// machine, the backlight curve and the JSON state API. The host simulation compiles
// this file unchanged.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LED_EFFECT_RAINBOW,
    LED_EFFECT_BREATHE,
    LED_EFFECT_SOLID,
    LED_EFFECT_BLINK,
    LED_EFFECT_CANDLE,
    LED_EFFECT_OFF,
    LED_EFFECT_COUNT,
} led_effect_t;

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
} led_rgb_t;

// What the user chooses. Brightness is the LCD backlight level in percent.
typedef struct {
    led_effect_t effect;
    led_rgb_t color; // Used by the breathe, solid and blink effects
    uint8_t brightness;
} led_settings_t;

#define LED_DEFAULT_BRIGHTNESS 60
#define LED_SETTINGS_DEFAULT() \
    ((led_settings_t){.effect = LED_EFFECT_RAINBOW, .color = {0xff, 0x40, 0x00}, .brightness = LED_DEFAULT_BRIGHTNESS})

// "rainbow", "breathe", ...: the names used by the web API and the led command.
const char *led_effect_id(led_effect_t effect);
// "Rainbow", "Breathe", ...: the names shown on the screen and in the web page.
const char *led_effect_label(led_effect_t effect);
bool led_effect_parse(const char *id, led_effect_t *out);
bool led_effect_uses_color(led_effect_t effect);

// Holding KEY1 steps through these colors.
#define LED_PALETTE_SIZE 8
#define LED_STATUS_JSON_MAX 768
extern const led_rgb_t led_palette[LED_PALETTE_SIZE];
// The palette color after the first palette entry equal to current, or the first entry.
led_rgb_t led_palette_next(led_rgb_t current);

void led_color_to_hex(led_rgb_t color, char out[8]);
// Accepts "#rrggbb" or "rrggbb".
bool led_color_parse(const char *text, led_rgb_t *out);

// The 8-bit color the virtual lamp shows at now_ms. Black for Off.
led_rgb_t led_effect_color(const led_settings_t *settings, uint64_t now_ms);
// True when the lamp is dark: the Off effect or brightness 0.
bool led_lamp_off(const led_settings_t *settings);

// KEY2 steps the brightness through these levels.
#define LED_BRIGHTNESS_STEPS 4
// The first step above brightness, wrapping to the lowest step.
uint8_t led_brightness_next(uint8_t brightness);

// LCD backlight PWM duty (LED_BACKLIGHT_BITS wide). The curve is M5GFX's StickS3
// backlight: 9 bits with an offset of 16/255, so 1% is the dimmest visible level.
// While the lamp is off the backlight stays at LED_BACKLIGHT_FLOOR_PCT so the
// status text remains readable.
#define LED_BACKLIGHT_BITS 9
#define LED_BACKLIGHT_FLOOR_PCT 5
uint16_t led_backlight_duty(const led_settings_t *settings);

// Debounced buttons: a short press is a click, holding one is a long press.
typedef enum {
    LED_BTN_NONE,
    LED_BTN_CLICK,
    LED_BTN_LONG_PRESS,
} led_btn_event_t;

#define LED_BTN_DEBOUNCE_MS 30
#define LED_BTN_LONG_PRESS_MS 700

typedef struct {
    bool raw;            // Last sampled level, true while pressed
    bool pressed;        // Debounced level
    bool long_reported;  // The current press already fired LED_BTN_LONG_PRESS
    uint64_t raw_since;  // When raw last changed
    uint64_t press_at;   // When the debounced press started
} led_button_t;

// A button held at start-up (KEY2 is the EspHub Bootloader key) does nothing until released.
void led_button_init(led_button_t *button, bool pressed, uint64_t now_ms);
led_btn_event_t led_button_update(led_button_t *button, bool pressed, uint64_t now_ms);

// The JSON update for a button event, or NULL. KEY1 click: next effect, KEY1 hold:
// next color, KEY2 click: next brightness step.
const char *led_button_action(bool key2, led_btn_event_t event);

// What the buttons do.
void led_settings_next_effect(led_settings_t *settings);
void led_settings_next_color(led_settings_t *settings);

// Applies a JSON object such as {"effect":"solid","color":"#00ff88","brightness":50}
// or {"next":"effect"|"color"|"brightness"}. Fields that are absent keep their value.
// On error the settings are unchanged and err holds a message.
bool led_settings_apply_json(led_settings_t *settings, const char *json, char *err, size_t err_len);

typedef struct {
    const char *board;   // "StickS3"
    const char *ip;      // "" while offline
    bool hub_connected;
} led_status_info_t;

// {"board":...,"effect":...,"effects":[...],"palette":[...],"color":"#rrggbb","brightness":60,"ip":...,"hub":true}
// Returns the length like snprintf.
int led_status_json(const led_settings_t *settings, const led_status_info_t *info, char *buf, size_t len);

#ifdef __cplusplus
}
#endif
