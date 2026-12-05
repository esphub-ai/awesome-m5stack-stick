// SPDX-License-Identifier: MIT
#include "led_logic.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"

#define PI 3.14159265358979323846
#define RAINBOW_PERIOD_MS 4000
#define BREATHE_PERIOD_MS 3000
#define BLINK_PERIOD_MS 1000
#define CANDLE_STEP_MS 90

static const struct {
    const char *id;
    const char *label;
    bool uses_color;
} k_effects[LED_EFFECT_COUNT] = {
    [LED_EFFECT_RAINBOW] = {"rainbow", "Rainbow", false},
    [LED_EFFECT_BREATHE] = {"breathe", "Breathe", true},
    [LED_EFFECT_SOLID] = {"solid", "Solid", true},
    [LED_EFFECT_BLINK] = {"blink", "Blink", true},
    [LED_EFFECT_CANDLE] = {"candle", "Candle", false},
    [LED_EFFECT_OFF] = {"off", "Off", false},
};

const led_rgb_t led_palette[LED_PALETTE_SIZE] = {
    {0xff, 0x40, 0x00}, // Orange
    {0xff, 0x00, 0x00}, // Red
    {0xff, 0xc0, 0x00}, // Yellow
    {0x00, 0xff, 0x40}, // Green
    {0x00, 0xd0, 0xff}, // Cyan
    {0x00, 0x30, 0xff}, // Blue
    {0xa0, 0x00, 0xff}, // Purple
    {0xff, 0xff, 0xff}, // White
};

const char *led_effect_id(led_effect_t effect)
{
    return effect < LED_EFFECT_COUNT ? k_effects[effect].id : "off";
}

const char *led_effect_label(led_effect_t effect)
{
    return effect < LED_EFFECT_COUNT ? k_effects[effect].label : "Off";
}

bool led_effect_parse(const char *id, led_effect_t *out)
{
    for (int i = 0; id && i < LED_EFFECT_COUNT; ++i) {
        if (strcmp(id, k_effects[i].id) == 0) {
            *out = (led_effect_t)i;
            return true;
        }
    }
    return false;
}

bool led_effect_uses_color(led_effect_t effect)
{
    return effect < LED_EFFECT_COUNT && k_effects[effect].uses_color;
}

static bool same_color(led_rgb_t a, led_rgb_t b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b;
}

led_rgb_t led_palette_next(led_rgb_t current)
{
    for (int i = 0; i < LED_PALETTE_SIZE; ++i) {
        if (same_color(led_palette[i], current)) {
            return led_palette[(i + 1) % LED_PALETTE_SIZE];
        }
    }
    return led_palette[0];
}

void led_color_to_hex(led_rgb_t color, char out[8])
{
    snprintf(out, 8, "#%02x%02x%02x", color.r, color.g, color.b);
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool led_color_parse(const char *text, led_rgb_t *out)
{
    if (!text) return false;
    if (text[0] == '#') text++;
    if (strlen(text) != 6) return false;
    uint8_t v[3];
    for (int i = 0; i < 3; ++i) {
        int hi = hex_digit(text[2 * i]);
        int lo = hex_digit(text[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        v[i] = (uint8_t)(hi * 16 + lo);
    }
    *out = (led_rgb_t){v[0], v[1], v[2]};
    return true;
}

static led_rgb_t scale(led_rgb_t c, double k)
{
    return (led_rgb_t){(uint8_t)(c.r * k + 0.5), (uint8_t)(c.g * k + 0.5), (uint8_t)(c.b * k + 0.5)};
}

// Full saturation and value; hue in [0, 1).
static led_rgb_t hue_to_rgb(double hue)
{
    double h = hue * 6.0;
    int sector = (int)h % 6;
    double f = h - floor(h);
    uint8_t up = (uint8_t)(255 * f + 0.5);
    uint8_t down = (uint8_t)(255 * (1 - f) + 0.5);
    switch (sector) {
    case 0: return (led_rgb_t){255, up, 0};
    case 1: return (led_rgb_t){down, 255, 0};
    case 2: return (led_rgb_t){0, 255, up};
    case 3: return (led_rgb_t){0, down, 255};
    case 4: return (led_rgb_t){up, 0, 255};
    default: return (led_rgb_t){255, 0, down};
    }
}

static uint32_t hash32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

led_rgb_t led_effect_color(const led_settings_t *settings, uint64_t now_ms)
{
    switch (settings->effect) {
    case LED_EFFECT_RAINBOW:
        return hue_to_rgb((double)(now_ms % RAINBOW_PERIOD_MS) / RAINBOW_PERIOD_MS);
    case LED_EFFECT_BREATHE: {
        double phase = (double)(now_ms % BREATHE_PERIOD_MS) / BREATHE_PERIOD_MS;
        double level = (1 - cos(2 * PI * phase)) / 2;          // 0 at the start of a breath
        return scale(settings->color, 0.03 + 0.97 * level * level); // Squared: looks even to the eye
    }
    case LED_EFFECT_SOLID:
        return settings->color;
    case LED_EFFECT_BLINK:
        return (now_ms % BLINK_PERIOD_MS) < BLINK_PERIOD_MS / 2 ? settings->color : (led_rgb_t){0, 0, 0};
    case LED_EFFECT_CANDLE: {
        // Smoothly interpolated random flicker of a warm flame.
        uint32_t step = (uint32_t)(now_ms / CANDLE_STEP_MS);
        double f = (double)(now_ms % CANDLE_STEP_MS) / CANDLE_STEP_MS;
        double a = (hash32(step) & 0xff) / 255.0;
        double b = (hash32(step + 1) & 0xff) / 255.0;
        double level = a + (b - a) * f;
        return scale((led_rgb_t){255, 110, 12}, 0.45 + 0.55 * level);
    }
    default:
        return (led_rgb_t){0, 0, 0};
    }
}

bool led_lamp_off(const led_settings_t *settings)
{
    return settings->effect == LED_EFFECT_OFF || settings->brightness == 0;
}

static const uint8_t k_brightness_steps[LED_BRIGHTNESS_STEPS] = {10, 30, 60, 100};

uint8_t led_brightness_next(uint8_t brightness)
{
    for (int i = 0; i < LED_BRIGHTNESS_STEPS; ++i) {
        if (k_brightness_steps[i] > brightness) return k_brightness_steps[i];
    }
    return k_brightness_steps[0];
}

// M5GFX Light_PWM::setBrightness() with the StickS3 backlight offset of 16.
#define BACKLIGHT_OFFSET 16

uint16_t led_backlight_duty(const led_settings_t *settings)
{
    unsigned pct = led_lamp_off(settings) ? LED_BACKLIGHT_FLOOR_PCT : settings->brightness;
    if (pct > 100) pct = 100;
    unsigned level = (pct * 255U + 50) / 100; // 0..255 like M5GFX setBrightness()
    if (level == 0) return 0;
    unsigned ofs = BACKLIGHT_OFFSET * 259U >> 8;
    uint32_t duty = level * (257U - ofs) + ofs * 255U + (1U << (15 - LED_BACKLIGHT_BITS));
    return (uint16_t)(duty >> (16 - LED_BACKLIGHT_BITS));
}

void led_button_init(led_button_t *button, bool pressed, uint64_t now_ms)
{
    *button = (led_button_t){
        .raw = pressed,
        .pressed = pressed,
        // A button held at start-up does nothing until it is released.
        .long_reported = pressed,
        .raw_since = now_ms,
        .press_at = now_ms,
    };
}

led_btn_event_t led_button_update(led_button_t *button, bool pressed, uint64_t now_ms)
{
    if (pressed != button->raw) {
        button->raw = pressed;
        button->raw_since = now_ms;
    }
    if (button->raw != button->pressed && now_ms - button->raw_since >= LED_BTN_DEBOUNCE_MS) {
        button->pressed = button->raw;
        if (button->pressed) {
            button->press_at = now_ms;
            button->long_reported = false;
        } else if (!button->long_reported) {
            return LED_BTN_CLICK;
        }
    }
    if (button->pressed && !button->long_reported && now_ms - button->press_at >= LED_BTN_LONG_PRESS_MS) {
        button->long_reported = true;
        return LED_BTN_LONG_PRESS;
    }
    return LED_BTN_NONE;
}

const char *led_button_action(bool key2, led_btn_event_t event)
{
    if (event == LED_BTN_CLICK) return key2 ? "{\"next\":\"brightness\"}" : "{\"next\":\"effect\"}";
    if (event == LED_BTN_LONG_PRESS && !key2) return "{\"next\":\"color\"}";
    return NULL;
}

void led_settings_next_effect(led_settings_t *settings)
{
    settings->effect = (led_effect_t)((settings->effect + 1) % LED_EFFECT_COUNT);
}

void led_settings_next_color(led_settings_t *settings)
{
    settings->color = led_palette_next(settings->color);
    // A new color is only visible in an effect that uses it.
    if (!led_effect_uses_color(settings->effect)) {
        settings->effect = LED_EFFECT_SOLID;
    }
}

static bool fail(char *err, size_t err_len, const char *message)
{
    if (err && err_len) snprintf(err, err_len, "%s", message);
    return false;
}

bool led_settings_apply_json(led_settings_t *settings, const char *json, char *err, size_t err_len)
{
    cJSON *root = cJSON_Parse(json);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return fail(err, err_len, "expected a JSON object");
    }
    led_settings_t next = *settings;
    bool ok = true;
    const cJSON *item;

    if ((item = cJSON_GetObjectItemCaseSensitive(root, "next"))) {
        const char *what = cJSON_GetStringValue(item);
        if (what && strcmp(what, "effect") == 0) {
            led_settings_next_effect(&next);
        } else if (what && strcmp(what, "color") == 0) {
            led_settings_next_color(&next);
        } else if (what && strcmp(what, "brightness") == 0) {
            next.brightness = led_brightness_next(next.brightness);
        } else {
            ok = fail(err, err_len, "next must be \"effect\", \"color\" or \"brightness\"");
        }
    }
    if (ok && (item = cJSON_GetObjectItemCaseSensitive(root, "effect"))) {
        if (!led_effect_parse(cJSON_GetStringValue(item), &next.effect)) {
            ok = fail(err, err_len, "unknown effect");
        }
    }
    if (ok && (item = cJSON_GetObjectItemCaseSensitive(root, "color"))) {
        if (!led_color_parse(cJSON_GetStringValue(item), &next.color)) {
            ok = fail(err, err_len, "color must be #rrggbb");
        }
    }
    if (ok && (item = cJSON_GetObjectItemCaseSensitive(root, "brightness"))) {
        double v = cJSON_GetNumberValue(item);
        if (!cJSON_IsNumber(item) || v < 0 || v > 100) {
            ok = fail(err, err_len, "brightness must be 0..100");
        } else {
            next.brightness = (uint8_t)(v + 0.5);
        }
    }
    cJSON_Delete(root);
    if (ok) *settings = next;
    return ok;
}

int led_status_json(const led_settings_t *settings, const led_status_info_t *info, char *buf, size_t len)
{
    char color[8];
    led_color_to_hex(settings->color, color);
    int n = snprintf(buf, len, "{\"board\":\"%s\",\"effect\":\"%s\",\"effects\":[", info->board,
                     led_effect_id(settings->effect));
    for (int i = 0; i < LED_EFFECT_COUNT && n >= 0 && (size_t)n < len; ++i) {
        n += snprintf(buf + n, len - n, "%s{\"id\":\"%s\",\"label\":\"%s\",\"color\":%s}", i ? "," : "",
                      k_effects[i].id, k_effects[i].label, k_effects[i].uses_color ? "true" : "false");
    }
    if (n >= 0 && (size_t)n < len) {
        n += snprintf(buf + n, len - n, "],\"palette\":[");
    }
    for (int i = 0; i < LED_PALETTE_SIZE && n >= 0 && (size_t)n < len; ++i) {
        char hex[8];
        led_color_to_hex(led_palette[i], hex);
        n += snprintf(buf + n, len - n, "%s\"%s\"", i ? "," : "", hex);
    }
    if (n >= 0 && (size_t)n < len) {
        n += snprintf(buf + n, len - n, "],\"color\":\"%s\",\"brightness\":%u,\"ip\":\"%s\",\"hub\":%s}", color,
                      (unsigned)settings->brightness, info->ip, info->hub_connected ? "true" : "false");
    }
    return n;
}
