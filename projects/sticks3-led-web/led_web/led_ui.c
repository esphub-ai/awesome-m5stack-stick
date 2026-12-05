// SPDX-License-Identifier: MIT
#include "led_ui.h"

#include <stdio.h>
#include <string.h>

#include "lvgl.h"

#define REFRESH_MS 40
#define CENTER_X (LED_UI_WIDTH / 2)
#define LAMP_CY 60
#define HALO_OUTER 116
#define HALO_INNER 98
#define CORE_SIZE 78
#define DOT_SIZE 6
#define DOT_PITCH 10
#define SWATCH_SIZE 12
#define BAR_WIDTH 107

static led_ui_reader_t s_read;
static lv_obj_t *s_halo_outer;
static lv_obj_t *s_halo_inner;
static lv_obj_t *s_core;
static lv_obj_t *s_name;
static lv_obj_t *s_dots[LED_EFFECT_COUNT];
static lv_obj_t *s_swatch;
static lv_obj_t *s_color;
static lv_obj_t *s_brightness;
static lv_obj_t *s_bar;
static lv_obj_t *s_wifi;
static led_ui_status_t s_shown;
static bool s_shown_off;
static bool s_first = true;

static lv_obj_t *plain_obj(lv_obj_t *parent)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return obj;
}

static lv_obj_t *circle(lv_obj_t *parent, lv_coord_t size)
{
    lv_obj_t *obj = plain_obj(parent);
    lv_obj_set_size(obj, size, size);
    lv_obj_set_pos(obj, CENTER_X - size / 2, LAMP_CY - size / 2);
    lv_obj_set_style_radius(obj, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    return obj;
}

// A label across the full width with centered text.
static lv_obj_t *centered_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, lv_coord_t y)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_style_text_font(obj, font, 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(obj, LED_UI_WIDTH - 4);
    lv_obj_set_pos(obj, 2, y);
    return obj;
}

static lv_color_t to_lv(led_rgb_t c)
{
    return lv_color_make(c.r, c.g, c.b);
}

static void show_lamp(led_rgb_t live, bool off)
{
    if (off) {
        lv_obj_add_flag(s_halo_outer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_halo_inner, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(s_core, lv_color_hex(0x1d1f25), 0);
        lv_obj_set_style_border_width(s_core, 2, 0);
        return;
    }
    lv_obj_clear_flag(s_halo_outer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_halo_inner, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_border_width(s_core, 0, 0);
    lv_color_t c = to_lv(live);
    lv_obj_set_style_bg_color(s_halo_outer, c, 0);
    lv_obj_set_style_bg_color(s_halo_inner, c, 0);
    lv_obj_set_style_bg_color(s_core, c, 0);
}

static void show_color(const led_settings_t *set)
{
    if (led_effect_uses_color(set->effect)) {
        char hex[8];
        led_color_to_hex(set->color, hex);
        lv_label_set_text(s_color, hex);
        lv_obj_set_style_text_color(s_color, lv_color_hex(0xe9eaee), 0);
        lv_obj_set_style_bg_color(s_swatch, to_lv(set->color), 0);
        lv_obj_clear_flag(s_swatch, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_label_set_text(s_color, set->effect == LED_EFFECT_OFF ? "Light off" : "Own colors");
        lv_obj_set_style_text_color(s_color, lv_color_hex(0x8a8a8a), 0);
        lv_obj_add_flag(s_swatch, LV_OBJ_FLAG_HIDDEN);
    }
}

static void refresh(lv_timer_t *timer)
{
    (void)timer;
    led_ui_status_t now = {0};
    s_read(&now);
    const led_settings_t *set = &now.settings;

    if (s_first || set->effect != s_shown.settings.effect) {
        lv_label_set_text(s_name, led_effect_label(set->effect));
        for (int i = 0; i < LED_EFFECT_COUNT; ++i) {
            lv_obj_set_style_bg_color(s_dots[i], lv_color_hex(i == (int)set->effect ? 0xffffff : 0x3a3a3a), 0);
        }
    }
    if (s_first || set->effect != s_shown.settings.effect ||
        memcmp(&set->color, &s_shown.settings.color, sizeof(set->color)) != 0) {
        show_color(set);
    }
    if (s_first || set->brightness != s_shown.settings.brightness) {
        lv_label_set_text_fmt(s_brightness, "Brightness %u%%", (unsigned)set->brightness);
        lv_bar_set_value(s_bar, set->brightness, LV_ANIM_OFF);
    }
    if (s_first || strcmp(now.ip, s_shown.ip) != 0) {
        if (now.ip[0]) {
            lv_label_set_text_fmt(s_wifi, LV_SYMBOL_WIFI " http://%s/", now.ip);
            lv_obj_set_style_text_color(s_wifi, lv_color_hex(0x4cd964), 0);
        } else {
            lv_label_set_text(s_wifi, LV_SYMBOL_WIFI " Connecting...");
            lv_obj_set_style_text_color(s_wifi, lv_color_hex(0x8a8a8a), 0);
        }
    }
    bool off = led_lamp_off(set);
    if (off) now.live = (led_rgb_t){0, 0, 0};
    if (s_first || off != s_shown_off || memcmp(&now.live, &s_shown.live, sizeof(now.live)) != 0) {
        show_lamp(now.live, off);
    }
    s_shown = now;
    s_shown_off = off;
    s_first = false;
}

void led_ui_create(led_ui_reader_t read)
{
    s_read = read;
    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    // The virtual lamp: a bulb with two translucent halos.
    s_halo_outer = circle(scr, HALO_OUTER);
    lv_obj_set_style_bg_opa(s_halo_outer, LV_OPA_20, 0);
    s_halo_inner = circle(scr, HALO_INNER);
    lv_obj_set_style_bg_opa(s_halo_inner, LV_OPA_40, 0);
    s_core = circle(scr, CORE_SIZE);
    lv_obj_set_style_border_color(s_core, lv_color_hex(0x2a2d35), 0);

    s_name = centered_label(scr, &lv_font_montserrat_20, 0xffffff, 122);
    const lv_coord_t dots_x = (LED_UI_WIDTH - (LED_EFFECT_COUNT - 1) * DOT_PITCH - DOT_SIZE) / 2;
    for (int i = 0; i < LED_EFFECT_COUNT; ++i) {
        s_dots[i] = plain_obj(scr);
        lv_obj_set_size(s_dots[i], DOT_SIZE, DOT_SIZE);
        lv_obj_set_pos(s_dots[i], dots_x + i * DOT_PITCH, 150);
        lv_obj_set_style_radius(s_dots[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(s_dots[i], LV_OPA_COVER, 0);
    }

    // Color: a swatch and the hex value, centered as a row.
    lv_obj_t *row = plain_obj(scr);
    lv_obj_set_size(row, LED_UI_WIDTH, 16);
    lv_obj_set_pos(row, 0, 162);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 6, 0);
    s_swatch = plain_obj(row);
    lv_obj_set_size(s_swatch, SWATCH_SIZE, SWATCH_SIZE);
    lv_obj_set_style_radius(s_swatch, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_swatch, LV_OPA_COVER, 0);
    s_color = lv_label_create(row);
    lv_obj_set_style_text_font(s_color, &lv_font_montserrat_12, 0);

    s_brightness = centered_label(scr, &lv_font_montserrat_12, 0xb0b0b0, 180);
    s_bar = lv_bar_create(scr);
    lv_obj_remove_style_all(s_bar);
    lv_obj_set_size(s_bar, BAR_WIDTH, 6);
    lv_obj_set_pos(s_bar, (LED_UI_WIDTH - BAR_WIDTH) / 2, 197);
    lv_bar_set_range(s_bar, 0, 100);
    lv_obj_set_style_radius(s_bar, 3, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(0x2a2d35), LV_PART_MAIN);
    lv_obj_set_style_radius(s_bar, 3, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(0xe9eaee), LV_PART_INDICATOR);

    // The web address may wrap onto a second line.
    s_wifi = centered_label(scr, &lv_font_montserrat_12, 0x8a8a8a, 208);
    lv_label_set_long_mode(s_wifi, LV_LABEL_LONG_WRAP);

    refresh(NULL);
    lv_timer_create(refresh, REFRESH_MS, NULL);
}
