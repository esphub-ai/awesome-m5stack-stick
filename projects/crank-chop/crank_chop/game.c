#include "game.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "chain_encoder.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "font8x8_basic.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sfx.h"

static const char *TAG = "game";

/* ---- Palette (warm Playdate-meets-arcade kitchen) ---- */
#define C_BG_WALL      RGB565(24, 34, 36)
#define C_BG_TILE      RGB565(30, 44, 46)
#define C_HUD_BG       RGB565(16, 22, 26)
#define C_WOOD_TOP     RGB565(214, 158, 92)
#define C_WOOD_MID     RGB565(186, 128, 66)
#define C_WOOD_DARK    RGB565(132, 84, 40)
#define C_WOOD_SHADOW  RGB565(14, 18, 20)

#define C_CUC_DARK     RGB565(24, 118, 52)
#define C_CUC_MID      RGB565(46, 176, 78)
#define C_CUC_HI       RGB565(118, 228, 124)
#define C_CUC_FLESH    RGB565(214, 248, 188)
#define C_CUC_CORE     RGB565(242, 255, 224)

#define C_GOLD_DARK    RGB565(190, 124, 16)
#define C_GOLD_MID     RGB565(250, 200, 42)
#define C_GOLD_HI      RGB565(255, 246, 160)
#define C_GOLD_FLESH   RGB565(255, 244, 192)

#define C_CAR_DARK     RGB565(196, 80, 18)
#define C_CAR_MID      RGB565(245, 124, 32)
#define C_CAR_HI       RGB565(255, 178, 96)
#define C_CAR_FLESH    RGB565(255, 210, 124)

#define C_BOMB_DARK    RGB565(42, 42, 50)
#define C_BOMB_MID     RGB565(74, 74, 88)
#define C_BOMB_RED     RGB565(242, 54, 54)
#define C_BOMB_SPARK   RGB565(255, 220, 72)

#define C_STEEL_HI     RGB565(244, 248, 255)
#define C_STEEL_MID    RGB565(196, 208, 222)
#define C_STEEL_DARK   RGB565(126, 140, 158)
#define C_HANDLE       RGB565(112, 62, 32)
#define C_HANDLE_HI    RGB565(152, 88, 48)

#define C_WHITE        RGB565(255, 255, 255)
#define C_CREAM        RGB565(250, 244, 224)
#define C_GRAY         RGB565(140, 154, 164)
#define C_GREEN        RGB565(72, 232, 114)
#define C_YELLOW       RGB565(255, 214, 64)
#define C_RED          RGB565(248, 72, 72)
#define C_CYAN         RGB565(74, 218, 245)

/* ---- Layout ---- */
#define HUD_H          22
#define BOARD_Y        86
#define BOARD_H        38
#define KNIFE_X        148
#define CUC_Y          72
#define CUC_H          28
#define DETENTS_PER_CHOP 4.0f

typedef enum {
    MODE_ZEN = 0,
    MODE_RUSH = 1,
} game_mode_t;

typedef enum {
    STATE_TITLE = 0,
    STATE_PLAYING,
    STATE_RESULT,
} game_state_t;

typedef enum {
    ITEM_CUCUMBER = 0,
    ITEM_GOLD_CUCUMBER,
    ITEM_CARROT,
    ITEM_BOMB,
} item_kind_t;

typedef struct {
    bool active;
    float x, y;
    float vx, vy;
    float angle;
    float vangle;
    item_kind_t kind;
} slice_fx_t;

typedef struct {
    bool active;
    float x, y;
    float vx, vy;
    float life;
    uint16_t color;
    uint8_t size;
} particle_t;

typedef struct {
    bool active;
    float x, y;
    float vy;
    float life;
    uint16_t color;
    char text[12];
} popup_t;

#define MAX_SLICES     16
#define MAX_PARTICLES  36
#define MAX_POPUPS     6
#define CPS_WINDOW_SZ  20

typedef struct {
    game_state_t state;
    game_mode_t mode;

    /* Item currently on cutting board */
    item_kind_t item_kind;
    int item_slices_left;
    int item_slices_total;
    float item_slide_in;  /* 0..1 animation */
    float bomb_timer;     /* seconds remaining before bomb safely slides past */

    /* Crank-driven knife */
    float crank_phase;    /* 0 .. 2*PI -> chop at wraparound */
    float knife_lift;     /* 0 = resting on board, 1 = high */
    float slash_flash;    /* 0..1 */
    float stun_timer;     /* >0 when chopped a bomb */
    float shake_timer;
    float shake_mag;

    /* Score & pacing */
    int score;
    int total_chops;
    int streak;
    int best_rush;
    int best_zen;
    float rush_time_left;
    float cps;
    float max_cps;
    bool fever;
    int64_t chop_times[CPS_WINDOW_SZ];
    int chop_time_idx;

    /* Visual FX */
    slice_fx_t slices[MAX_SLICES];
    particle_t particles[MAX_PARTICLES];
    popup_t popups[MAX_POPUPS];
    uint32_t frame;
    uint32_t rng;
    float rgb_flash_t;
    uint8_t rgb_r, rgb_g, rgb_b;

    /* Input state */
    bool prev_key1;
    bool prev_key2;
    int64_t key2_down_us;
    bool key2_long_handled;
    float result_lock_t;
} game_t;

static game_t g;

/* ---- Tiny deterministic RNG ---- */
static uint32_t rng_next(void)
{
    g.rng ^= g.rng << 13;
    g.rng ^= g.rng >> 17;
    g.rng ^= g.rng << 5;
    return g.rng;
}

static float rng_f(float lo, float hi)
{
    return lo + ((float)(rng_next() & 0xFFFFU) / 65535.0f) * (hi - lo);
}

/* ---- NVS high-score storage (private "chop" namespace) ---- */
static void scores_load(void)
{
    nvs_handle_t h;
    if (nvs_open("chop", NVS_READONLY, &h) != ESP_OK) return;
    int32_t v = 0;
    if (nvs_get_i32(h, "best_rush", &v) == ESP_OK && v > 0) g.best_rush = (int)v;
    if (nvs_get_i32(h, "best_zen", &v) == ESP_OK && v > 0) g.best_zen = (int)v;
    nvs_close(h);
}

static void scores_save(void)
{
    nvs_handle_t h;
    if (nvs_open("chop", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i32(h, "best_rush", g.best_rush);
    nvs_set_i32(h, "best_zen", g.best_zen);
    nvs_commit(h);
    nvs_close(h);
}

/* ---- 2D Software Drawing Primitives ---- */
static inline void put_px(int x, int y, uint16_t col)
{
    if ((unsigned)x < CANVAS_W && (unsigned)y < CANVAS_H) {
        board_canvas()[y * CANVAS_W + x] = col;
    }
}

static void fill_rect(int x, int y, int w, int h, uint16_t col)
{
    if (w <= 0 || h <= 0) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > CANVAS_W) w = CANVAS_W - x;
    if (y + h > CANVAS_H) h = CANVAS_H - y;
    if (w <= 0 || h <= 0) return;
    uint16_t *fb = board_canvas();
    for (int row = y; row < y + h; ++row) {
        uint16_t *line = fb + row * CANVAS_W + x;
        for (int c = 0; c < w; ++c) {
            line[c] = col;
        }
    }
}

static void draw_rect_outline(int x, int y, int w, int h, uint16_t col)
{
    fill_rect(x, y, w, 1, col);
    fill_rect(x, y + h - 1, w, 1, col);
    fill_rect(x, y, 1, h, col);
    fill_rect(x + w - 1, y, 1, h, col);
}

static void fill_circle(int cx, int cy, int r, uint16_t col)
{
    int r2 = r * r;
    for (int dy = -r; dy <= r; ++dy) {
        int y = cy + dy;
        if ((unsigned)y >= CANVAS_H) continue;
        int dx_max = (int)sqrtf((float)(r2 - dy * dy));
        int x0 = cx - dx_max;
        int x1 = cx + dx_max;
        if (x0 < 0) x0 = 0;
        if (x1 >= CANVAS_W) x1 = CANVAS_W - 1;
        uint16_t *line = board_canvas() + y * CANVAS_W;
        for (int x = x0; x <= x1; ++x) {
            line[x] = col;
        }
    }
}

static void fill_ellipse(int cx, int cy, int rx, int ry, uint16_t col)
{
    if (rx <= 0 || ry <= 0) return;
    for (int dy = -ry; dy <= ry; ++dy) {
        int y = cy + dy;
        if ((unsigned)y >= CANVAS_H) continue;
        float ny = (float)dy / (float)ry;
        float nx = sqrtf(fmaxf(0.0f, 1.0f - ny * ny));
        int dx_max = (int)(nx * (float)rx);
        int x0 = cx - dx_max;
        int x1 = cx + dx_max;
        if (x0 < 0) x0 = 0;
        if (x1 >= CANVAS_W) x1 = CANVAS_W - 1;
        uint16_t *line = board_canvas() + y * CANVAS_W;
        for (int x = x0; x <= x1; ++x) {
            line[x] = col;
        }
    }
}

static void draw_char(int x, int y, char c, int scale, uint16_t col)
{
    const unsigned char *glyph = font8x8_basic[(unsigned char)c & 0x7F];
    for (int gy = 0; gy < 8; ++gy) {
        unsigned char bits = glyph[gy];
        for (int gx = 0; gx < 8; ++gx) {
            if (bits & (1U << gx)) {
                fill_rect(x + gx * scale, y + gy * scale, scale, scale, col);
            }
        }
    }
}

static void draw_text(int x, int y, const char *s, int scale, uint16_t col)
{
    for (; *s; ++s) {
        draw_char(x, y, *s, scale, col);
        x += 8 * scale;
    }
}

static void draw_text_shadow(int x, int y, const char *s, int scale, uint16_t col)
{
    draw_text(x + 1, y + 1, s, scale, C_WOOD_SHADOW);
    draw_text(x, y, s, scale, col);
}

static void draw_text_centered(int y, const char *s, int scale, uint16_t col)
{
    int w = (int)strlen(s) * 8 * scale;
    draw_text_shadow((CANVAS_W - w) / 2, y, s, scale, col);
}

static void hsv_to_rgb(float h, uint8_t *r, uint8_t *g_out, uint8_t *b)
{
    float s = fmodf(h, 360.0f);
    if (s < 0) s += 360.0f;
    float c = 1.0f;
    float x = c * (1.0f - fabsf(fmodf(s / 60.0f, 2.0f) - 1.0f));
    float rf = 0, gf = 0, bf = 0;
    if (s < 60)       { rf = c; gf = x; }
    else if (s < 120) { rf = x; gf = c; }
    else if (s < 180) { gf = c; bf = x; }
    else if (s < 240) { gf = x; bf = c; }
    else if (s < 300) { rf = x; bf = c; }
    else              { rf = c; bf = x; }
    *r = (uint8_t)(rf * 255.0f);
    *g_out = (uint8_t)(gf * 255.0f);
    *b = (uint8_t)(bf * 255.0f);
}

/* ---- FX Spawners ---- */
static void spawn_popup(float x, float y, const char *txt, uint16_t col)
{
    for (int i = 0; i < MAX_POPUPS; ++i) {
        if (!g.popups[i].active) {
            g.popups[i].active = true;
            g.popups[i].x = x;
            g.popups[i].y = y;
            g.popups[i].vy = -34.0f;
            g.popups[i].life = 0.65f;
            g.popups[i].color = col;
            snprintf(g.popups[i].text, sizeof(g.popups[i].text), "%s", txt);
            return;
        }
    }
}

static void spawn_particles(float x, float y, uint16_t col1, uint16_t col2, int count)
{
    int spawned = 0;
    for (int i = 0; i < MAX_PARTICLES && spawned < count; ++i) {
        if (!g.particles[i].active) {
            g.particles[i].active = true;
            g.particles[i].x = x + rng_f(-3.0f, 3.0f);
            g.particles[i].y = y + rng_f(-8.0f, 8.0f);
            g.particles[i].vx = rng_f(28.0f, 135.0f) * ((rng_next() & 7) == 0 ? -0.5f : 1.0f);
            g.particles[i].vy = rng_f(-125.0f, -30.0f);
            g.particles[i].life = rng_f(0.28f, 0.58f);
            g.particles[i].color = (spawned & 1) ? col1 : col2;
            g.particles[i].size = (uint8_t)((rng_next() & 1) ? 3 : 2);
            spawned++;
        }
    }
}

static void spawn_slice(item_kind_t kind)
{
    for (int i = 0; i < MAX_SLICES; ++i) {
        if (!g.slices[i].active) {
            g.slices[i].active = true;
            g.slices[i].x = (float)(KNIFE_X + 6);
            g.slices[i].y = (float)(CUC_Y + CUC_H / 2);
            g.slices[i].vx = rng_f(72.0f, 138.0f);
            g.slices[i].vy = rng_f(-115.0f, -55.0f);
            g.slices[i].angle = rng_f(0.0f, 6.28f);
            g.slices[i].vangle = rng_f(6.0f, 14.0f);
            g.slices[i].kind = kind;
            return;
        }
    }
}

/* ---- Item Spawning ---- */
static void spawn_next_item(bool allow_bomb)
{
    uint32_t r = rng_next() % 100;
    if (allow_bomb && g.mode == MODE_RUSH && g.total_chops >= 6 && r < 15) {
        g.item_kind = ITEM_BOMB;
        g.item_slices_total = 1;
        g.item_slices_left = 1;
        g.bomb_timer = 0.85f;
    } else if (r < 24) {
        g.item_kind = ITEM_GOLD_CUCUMBER;
        g.item_slices_total = 8;
        g.item_slices_left = 8;
    } else if (r < 40) {
        g.item_kind = ITEM_CARROT;
        g.item_slices_total = 9;
        g.item_slices_left = 9;
    } else {
        g.item_kind = ITEM_CUCUMBER;
        g.item_slices_total = 10 + (int)(rng_next() % 4);
        g.item_slices_left = g.item_slices_total;
    }
    g.item_slide_in = 0.0f;
}

static void start_game(void)
{
    g.state = STATE_PLAYING;
    g.score = 0;
    g.total_chops = 0;
    g.streak = 0;
    g.rush_time_left = 30.0f;
    g.cps = 0.0f;
    g.max_cps = 0.0f;
    g.fever = false;
    g.crank_phase = 0.0f;
    g.knife_lift = 1.0f;
    g.slash_flash = 0.0f;
    g.stun_timer = 0.0f;
    g.shake_timer = 0.0f;
    memset(g.chop_times, 0, sizeof(g.chop_times));
    memset(g.slices, 0, sizeof(g.slices));
    memset(g.particles, 0, sizeof(g.particles));
    memset(g.popups, 0, sizeof(g.popups));
    spawn_next_item(false);
    g.item_slide_in = 1.0f;
}

static void update_cps(int64_t now_us)
{
    int count = 0;
    for (int i = 0; i < CPS_WINDOW_SZ; ++i) {
        if (g.chop_times[i] > 0 && (now_us - g.chop_times[i]) <= 1000000LL) {
            count++;
        }
    }
    g.cps = g.cps * 0.72f + (float)count * 0.28f;
    if (g.cps > g.max_cps) g.max_cps = g.cps;
}

static void trigger_chop(int64_t now_us)
{
    if (g.stun_timer > 0.0f) return;

    g.slash_flash = 1.0f;
    g.shake_timer = 0.085f;
    g.shake_mag = g.fever ? 3.5f : 2.2f;

    if (g.item_kind == ITEM_BOMB) {
        /* Oops! Chopped the bomb -> metallic clang + brief stun */
        g.stun_timer = 0.50f;
        g.streak = 0;
        g.fever = false;
        g.shake_timer = 0.22f;
        g.shake_mag = 5.0f;
        g.rgb_r = 255; g.rgb_g = 20; g.rgb_b = 20;
        g.rgb_flash_t = 0.45f;
        spawn_particles((float)KNIFE_X, (float)(CUC_Y + 14), C_BOMB_RED, C_BOMB_SPARK, 14);
        spawn_popup((float)(KNIFE_X - 24), (float)(CUC_Y - 12), "CLANG!", C_RED);
        sfx_play(SFX_CLANG, 0);
        spawn_next_item(false);
        return;
    }

    g.chop_times[g.chop_time_idx] = now_us;
    g.chop_time_idx = (g.chop_time_idx + 1) % CPS_WINDOW_SZ;
    update_cps(now_us);

    g.total_chops++;
    g.streak++;
    bool prev_fever = g.fever;
    g.fever = (g.cps >= 4.5f || g.streak >= 18);
    if (g.fever && !prev_fever) {
        sfx_play(SFX_FEVER, 0);
        spawn_popup((float)(KNIFE_X - 30), (float)(CUC_Y - 22), "FEVER x2!", C_YELLOW);
    }

    int base_pts = 1;
    uint16_t p1 = C_CUC_HI, p2 = C_CUC_FLESH;
    if (g.item_kind == ITEM_GOLD_CUCUMBER) {
        base_pts = 5;
        p1 = C_GOLD_HI; p2 = C_GOLD_MID;
    } else if (g.item_kind == ITEM_CARROT) {
        base_pts = 2;
        p1 = C_CAR_HI; p2 = C_CAR_MID;
    }
    int pts = base_pts * (g.fever ? 2 : 1);
    g.score += pts;

    if (g.mode == MODE_ZEN && g.score > g.best_zen) {
        g.best_zen = g.score;
    }

    spawn_slice(g.item_kind);
    spawn_particles((float)KNIFE_X, (float)(CUC_Y + 12), p1, p2, g.fever ? 10 : 7);

    char pop[12];
    if (g.item_kind == ITEM_GOLD_CUCUMBER) {
        snprintf(pop, sizeof(pop), "+%d GOLD!", pts);
        spawn_popup((float)(KNIFE_X - 28), (float)(CUC_Y - 14), pop, C_YELLOW);
        sfx_play(SFX_GOLD, 0);
        g.rgb_r = 255; g.rgb_g = 200; g.rgb_b = 20;
        g.rgb_flash_t = 0.25f;
    } else {
        if (pts > 1 || (g.total_chops % 5) == 0) {
            snprintf(pop, sizeof(pop), "+%d", pts);
            spawn_popup((float)(KNIFE_X - 10), (float)(CUC_Y - 10), pop, g.fever ? C_YELLOW : C_GREEN);
        }
        uint8_t step = (uint8_t)(g.streak > 12 ? 12 : g.streak);
        sfx_play(SFX_CHOP, step);
        g.rgb_r = 30; g.rgb_g = 255; g.rgb_b = 80;
        g.rgb_flash_t = 0.14f;
    }

    g.item_slices_left--;
    if (g.item_slices_left <= 0) {
        spawn_next_item(true);
    }
}

static void flick_bomb(void)
{
    if (g.item_kind != ITEM_BOMB) return;
    g.score += 3;
    g.streak += 2;
    spawn_particles((float)KNIFE_X, (float)(CUC_Y + 14), C_CYAN, C_WHITE, 10);
    spawn_popup((float)(KNIFE_X - 24), (float)(CUC_Y - 14), "+3 FLICK!", C_CYAN);
    sfx_play(SFX_GOLD, 0);
    spawn_next_item(false);
}

/* ---- Rendering ---- */
static void draw_kitchen_bg(int ox, int oy)
{
    fill_rect(0, HUD_H, CANVAS_W, CANVAS_H - HUD_H, C_BG_WALL);
    /* Subtle kitchen tile grid */
    for (int y = HUD_H + 12; y < BOARD_Y; y += 16) {
        fill_rect(0, y + oy, CANVAS_W, 1, C_BG_TILE);
    }
    for (int x = 16; x < CANVAS_W; x += 24) {
        fill_rect(x + ox, HUD_H, 1, BOARD_Y - HUD_H, C_BG_TILE);
    }

    /* Wooden cutting board */
    int bx = 8 + ox;
    int by = BOARD_Y + oy;
    int bw = CANVAS_W - 16;
    fill_rect(bx + 2, by + BOARD_H, bw, 4, C_WOOD_SHADOW);
    fill_rect(bx, by, bw, BOARD_H, C_WOOD_TOP);
    fill_rect(bx, by + BOARD_H - 7, bw, 7, C_WOOD_DARK);
    fill_rect(bx + 2, by + 2, bw - 4, 2, RGB565(234, 184, 118));
    /* Wood grain lines */
    fill_rect(bx + 12, by + 9, 86, 1, C_WOOD_MID);
    fill_rect(bx + 118, by + 15, 74, 1, C_WOOD_MID);
    fill_rect(bx + 26, by + 22, 130, 1, C_WOOD_MID);
    /* Cut groove mark right under knife */
    fill_rect(KNIFE_X + ox, by + 3, 2, BOARD_H - 12, C_WOOD_DARK);

    /* Fever glowing border on cutting board */
    if (g.fever && g.state == STATE_PLAYING) {
        uint8_t r, gr, b;
        hsv_to_rgb((float)(g.frame * 9 % 360), &r, &gr, &b);
        uint16_t glow = RGB565(r, gr, b);
        draw_rect_outline(bx - 1, by - 1, bw + 2, BOARD_H + 2, glow);
    }
}

static void draw_veggie_body(int ox, int oy)
{
    if (g.item_kind == ITEM_BOMB) {
        int bx = KNIFE_X - 18 + ox - (int)((1.0f - g.item_slide_in) * 60.0f);
        int by = CUC_Y + 14 + oy;
        fill_circle(bx + 2, by + 3, 14, C_WOOD_SHADOW);
        fill_circle(bx, by, 14, C_BOMB_DARK);
        fill_circle(bx - 3, by - 3, 8, C_BOMB_MID);
        fill_circle(bx - 5, by - 5, 3, C_WHITE);
        /* Fuse & flashing spark */
        fill_rect(bx - 2, by - 19, 4, 6, C_HANDLE);
        uint16_t sp = ((g.frame >> 2) & 1) ? C_BOMB_RED : C_BOMB_SPARK;
        fill_circle(bx + 3, by - 21, 4, sp);
        draw_text_shadow(bx - 18, by - 34, "HOLD!", 1, sp);
        return;
    }

    uint16_t c_dark = C_CUC_DARK, c_mid = C_CUC_MID, c_hi = C_CUC_HI, c_flesh = C_CUC_FLESH;
    if (g.item_kind == ITEM_GOLD_CUCUMBER) {
        c_dark = C_GOLD_DARK; c_mid = C_GOLD_MID; c_hi = C_GOLD_HI; c_flesh = C_GOLD_FLESH;
    } else if (g.item_kind == ITEM_CARROT) {
        c_dark = C_CAR_DARK; c_mid = C_CAR_MID; c_hi = C_CAR_HI; c_flesh = C_CAR_FLESH;
    }

    int len = 18 + g.item_slices_left * 11;
    if (len > 136) len = 136;
    int slide_off = (int)((1.0f - g.item_slide_in) * 90.0f);
    int right_x = KNIFE_X - 2 + ox - slide_off;
    int left_x = right_x - len;
    int cy = CUC_Y + CUC_H / 2 + oy;
    int ry = CUC_H / 2;

    /* Drop shadow on cutting board */
    fill_rect(left_x + 4, cy + ry - 2, len, 5, C_WOOD_DARK);

    /* Rounded left end */
    fill_ellipse(left_x + 7, cy, 8, ry, c_dark);
    fill_ellipse(left_x + 7, cy - 2, 6, ry - 4, c_mid);

    /* Main cylindrical cucumber body */
    fill_rect(left_x + 7, cy - ry, len - 7, CUC_H, c_dark);
    fill_rect(left_x + 7, cy - ry + 3, len - 7, CUC_H - 8, c_mid);
    /* Glossy top ridge highlight */
    fill_rect(left_x + 10, cy - ry + 5, len - 14, 3, c_hi);

    /* Characteristic cucumber skin bumps / stripes */
    for (int sx = left_x + 14; sx < right_x - 6; sx += 12) {
        fill_rect(sx, cy - ry + 1, 3, 2, c_dark);
        fill_rect(sx + 5, cy + 4, 3, 2, c_dark);
        put_px(sx + 1, cy - 2, c_hi);
    }

    /* Freshly sliced cross-section face at right_x */
    fill_ellipse(right_x, cy, 6, ry, c_dark);
    fill_ellipse(right_x, cy, 4, ry - 2, c_flesh);
    fill_ellipse(right_x, cy, 2, ry - 6, C_CUC_CORE);
    /* Tiny seeds */
    put_px(right_x, cy - 4, C_WOOD_TOP);
    put_px(right_x + 1, cy + 3, C_WOOD_TOP);
    put_px(right_x - 1, cy + 1, C_WOOD_TOP);

    if (g.item_kind == ITEM_GOLD_CUCUMBER && ((g.frame >> 2) & 1)) {
        fill_rect(left_x + 24, cy - ry - 4, 3, 3, C_GOLD_HI);
        fill_rect(right_x - 18, cy - ry - 6, 2, 2, C_WHITE);
    }
}

static void draw_slice_coin(const slice_fx_t *sl, int ox, int oy)
{
    int cx = (int)sl->x + ox;
    int cy = (int)sl->y + oy;
    uint16_t rim = C_CUC_DARK, flesh = C_CUC_FLESH;
    if (sl->kind == ITEM_GOLD_CUCUMBER) { rim = C_GOLD_DARK; flesh = C_GOLD_HI; }
    else if (sl->kind == ITEM_CARROT)   { rim = C_CAR_DARK;  flesh = C_CAR_FLESH; }

    /* Spinning perspective ellipse */
    int rx = 4 + (int)(fabsf(cosf(sl->angle)) * 6.0f);
    int ry = 9;
    fill_ellipse(cx, cy, rx, ry, rim);
    fill_ellipse(cx, cy, rx > 2 ? rx - 2 : 1, ry - 2, flesh);
    if (rx >= 4) {
        put_px(cx - 1, cy - 2, C_WOOD_TOP);
        put_px(cx + 1, cy + 2, C_WOOD_TOP);
    }
}

static void draw_knife(int ox, int oy)
{
    /* Knife Y slides cleanly between lifted (y=24) and chopped-into-board (y=60). */
    int lift_px = (int)(g.knife_lift * 34.0f);
    int ky = 60 - lift_px + oy;
    int kx = KNIFE_X - 4 + ox;

    /* Speed motion blur trail when spinning fast */
    if (g.cps >= 3.0f || g.slash_flash > 0.25f) {
        fill_rect(kx + 2, ky - 14, 18, 14, RGB565(90, 118, 126));
    }

    /* Cleaver steel blade */
    fill_rect(kx, ky, 22, 34, C_STEEL_MID);
    fill_rect(kx, ky, 22, 5, C_STEEL_DARK);       /* spine */
    fill_rect(kx + 1, ky + 6, 4, 24, C_STEEL_HI); /* specular sheen */
    fill_rect(kx, ky + 31, 22, 3, C_WHITE);       /* razor edge */
    fill_circle(kx + 16, ky + 9, 2, C_BG_WALL);   /* cleaver hanging hole */

    /* Wooden handle extending right */
    fill_rect(kx + 22, ky + 3, 28, 10, C_HANDLE);
    fill_rect(kx + 22, ky + 3, 28, 3, C_HANDLE_HI);
    fill_circle(kx + 28, ky + 8, 1, C_GOLD_HI);
    fill_circle(kx + 38, ky + 8, 1, C_GOLD_HI);

    /* Bright impact slash line on chop */
    if (g.slash_flash > 0.05f) {
        int h = (int)(g.slash_flash * 44.0f);
        fill_rect(KNIFE_X + ox, CUC_Y - 8 + oy, 3, h, g.fever ? C_YELLOW : C_WHITE);
    }
}

static void draw_hud(void)
{
    fill_rect(0, 0, CANVAS_W, HUD_H, C_HUD_BG);
    fill_rect(0, HUD_H - 1, CANVAS_W, 1, g.fever ? C_YELLOW : C_BG_TILE);

    char buf[32];
    if (g.state == STATE_PLAYING) {
        snprintf(buf, sizeof(buf), "%d", g.score);
        draw_text(6, 4, buf, 2, g.fever ? C_YELLOW : C_WHITE);

        /* Speed / CPS bar in middle */
        int bar_x = 92;
        int bar_w = 56;
        fill_rect(bar_x, 7, bar_w, 8, C_BG_WALL);
        int fill = (int)(fminf(g.cps / 8.0f, 1.0f) * (float)bar_w);
        uint16_t bcol = g.fever ? C_YELLOW : (g.cps >= 3.0f ? C_GREEN : C_CYAN);
        fill_rect(bar_x, 7, fill, 8, bcol);
        draw_rect_outline(bar_x, 7, bar_w, 8, C_GRAY);

        if (g.mode == MODE_RUSH) {
            snprintf(buf, sizeof(buf), "%4.1fs", g.rush_time_left);
            draw_text(162, 6, buf, 1, g.rush_time_left <= 5.0f ? C_RED : C_CREAM);
        } else {
            draw_text(162, 6, g.fever ? "FEVER!" : "ZEN", 1, g.fever ? C_YELLOW : C_GREEN);
        }

        /* Live encoder indicator dot */
        bool enc_ok = chain_encoder_is_connected();
        fill_circle(230, 10, 4, enc_ok ? C_GREEN : C_RED);
    } else {
        draw_text(6, 7, "CRANK CHOP", 1, C_GREEN);
        bool enc_ok = chain_encoder_is_connected();
        draw_text(156, 7, enc_ok ? "ENC:OK" : "ENC:..", 1, enc_ok ? C_GREEN : C_YELLOW);
        fill_circle(228, 10, 4, enc_ok ? C_GREEN : C_YELLOW);
    }
}

static void render_title(void)
{
    draw_hud();
    draw_kitchen_bg(0, 0);
    g.item_kind = ITEM_CUCUMBER;
    g.item_slices_left = 10;
    g.item_slide_in = 1.0f;
    g.knife_lift = 0.55f + 0.35f * sinf((float)g.frame * 0.14f);
    draw_veggie_body(0, 0);
    draw_knife(0, 0);

    draw_text_centered(28, "CRANK CHOP", 2, C_YELLOW);

    /* Mode selector pill */
    const char *m_txt = (g.mode == MODE_ZEN) ? "< ZEN ENDLESS >" : "<  30s RUSH   >";
    draw_text_centered(52, m_txt, 1, C_CYAN);

    /* Bottom prompt on board */
    if ((g.frame / 18) % 2 == 0) {
        draw_text_centered(100, "SPIN KNOB TO CHOP!", 1, C_WHITE);
    } else {
        draw_text_centered(100, "BTN:MODE  KEY2:FLIP", 1, C_CREAM);
    }
    char best[32];
    snprintf(best, sizeof(best), "BEST ZEN:%d RUSH:%d", g.best_zen, g.best_rush);
    draw_text_centered(122, best, 1, C_GRAY);
}

static void render_playing(void)
{
    int ox = 0, oy = 0;
    if (g.shake_timer > 0.0f) {
        ox = (int)rng_f(-g.shake_mag, g.shake_mag);
        oy = (int)rng_f(-g.shake_mag, g.shake_mag);
    }

    draw_hud();
    draw_kitchen_bg(ox, oy);
    draw_veggie_body(ox, oy);

    for (int i = 0; i < MAX_SLICES; ++i) {
        if (g.slices[i].active) draw_slice_coin(&g.slices[i], ox, oy);
    }
    draw_knife(ox, oy);

    for (int i = 0; i < MAX_PARTICLES; ++i) {
        if (g.particles[i].active) {
            fill_rect((int)g.particles[i].x + ox, (int)g.particles[i].y + oy,
                      g.particles[i].size, g.particles[i].size, g.particles[i].color);
        }
    }
    for (int i = 0; i < MAX_POPUPS; ++i) {
        if (g.popups[i].active) {
            draw_text_shadow((int)g.popups[i].x, (int)g.popups[i].y,
                             g.popups[i].text, 1, g.popups[i].color);
        }
    }

    /* Bottom subtle hint */
    char foot[32];
    if (g.mode == MODE_RUSH && g.item_kind == ITEM_BOMB) {
        draw_text_centered(125, "PAUSE OR CLICK TO FLICK!", 1, C_YELLOW);
    } else {
        snprintf(foot, sizeof(foot), "%.1f/s  STREAK:%d", g.cps, g.streak);
        draw_text(10, 125, foot, 1, C_GRAY);
        draw_text(172, 125, "BTN:MODE", 1, C_GRAY);
    }
}

static void render_result(void)
{
    draw_hud();
    fill_rect(0, HUD_H, CANVAS_W, CANVAS_H - HUD_H, C_BG_WALL);
    draw_rect_outline(10, 28, CANVAS_W - 20, 98, C_YELLOW);

    draw_text_centered(34, "TIME UP!", 2, C_YELLOW);

    char line[32];
    snprintf(line, sizeof(line), "SCORE: %d", g.score);
    draw_text_centered(58, line, 2, C_WHITE);

    const char *rank = "APPRENTICE";
    uint16_t rcol = C_GRAY;
    if (g.score >= 220)      { rank = "S+ CUCUMBER GOD!"; rcol = C_YELLOW; }
    else if (g.score >= 140) { rank = "S  MASTER CHEF!";  rcol = C_GREEN; }
    else if (g.score >= 80)  { rank = "A  SPEED KNIFE";   rcol = C_CYAN; }
    else if (g.score >= 40)  { rank = "B  SALAD PRO";     rcol = C_CREAM; }
    draw_text_centered(80, rank, 1, rcol);

    snprintf(line, sizeof(line), "MAX %.1f/s  BEST:%d", g.max_cps, g.best_rush);
    draw_text_centered(96, line, 1, C_CREAM);
    draw_text_centered(112, "SPIN OR CLICK TO RETRY", 1, C_GREEN);
}

/* ---- RGB LED Mood ---- */
static void update_encoder_rgb(float dt)
{
    if (!chain_encoder_is_connected()) return;
    if (g.rgb_flash_t > 0.0f) {
        g.rgb_flash_t -= dt;
        chain_encoder_set_rgb(g.rgb_r, g.rgb_g, g.rgb_b);
        return;
    }
    if (g.state == STATE_PLAYING) {
        if (g.item_kind == ITEM_BOMB) {
            uint8_t v = ((g.frame >> 2) & 1) ? 255 : 40;
            chain_encoder_set_rgb(v, 10, 10);
        } else if (g.fever) {
            uint8_t r, gr, b;
            hsv_to_rgb((float)(g.frame * 12 % 360), &r, &gr, &b);
            chain_encoder_set_rgb(r, gr, b);
        } else {
            chain_encoder_set_rgb(20, 120, 40);
        }
    } else if (g.state == STATE_TITLE) {
        uint8_t pulse = (uint8_t)(40 + 40 * (0.5f + 0.5f * sinf((float)g.frame * 0.08f)));
        chain_encoder_set_rgb(10, pulse, 25);
    } else {
        chain_encoder_set_rgb(160, 130, 20);
    }
}

void game_run(void)
{
    memset(&g, 0, sizeof(g));
    g.rng = (uint32_t)esp_timer_get_time() ^ 0xA5A51234U;
    g.mode = MODE_ZEN;
    g.state = STATE_TITLE;
    scores_load();

    int64_t last_us = esp_timer_get_time();

    for (;;) {
        int64_t now_us = esp_timer_get_time();
        float dt = (float)(now_us - last_us) * 1e-6f;
        if (dt < 0.001f) dt = 0.001f;
        if (dt > 0.05f) dt = 0.05f;
        last_us = now_us;
        g.frame++;

        /* Poll Chain Encoder + StickS3 physical keys */
        int32_t enc_delta = chain_encoder_take_delta();
        bool enc_click = chain_encoder_take_click();

        bool k1 = board_key1_pressed();
        bool k2 = board_key2_pressed();
        bool k1_edge = (k1 && !g.prev_key1);
        bool k2_short = false;
        bool k2_long = false;
        if (k2 && !g.prev_key2) {
            g.key2_down_us = now_us;
            g.key2_long_handled = false;
        } else if (k2 && !g.key2_long_handled && (now_us - g.key2_down_us) > 650000LL) {
            k2_long = true;
            g.key2_long_handled = true;
        } else if (!k2 && g.prev_key2 && !g.key2_long_handled) {
            k2_short = true;
        }
        g.prev_key1 = k1;
        g.prev_key2 = k2;

        if (k2_short) {
            board_toggle_flip();
        }

        if (g.state == STATE_TITLE) {
            if (enc_click || k2_long) {
                g.mode = (g.mode == MODE_ZEN) ? MODE_RUSH : MODE_ZEN;
                sfx_play(SFX_CHOP, 4);
            } else if (abs((int)enc_delta) >= 2 || k1_edge) {
                start_game();
                trigger_chop(now_us);
            }
            render_title();
        } else if (g.state == STATE_PLAYING) {
            if (k2_long) {
                if (g.mode == MODE_ZEN) scores_save();
                g.mode = (g.mode == MODE_ZEN) ? MODE_RUSH : MODE_ZEN;
                start_game();
                sfx_play(SFX_CHOP, 6);
            } else if (enc_click) {
                if (g.item_kind == ITEM_BOMB) {
                    flick_bomb();
                } else {
                    if (g.mode == MODE_ZEN) scores_save();
                    g.mode = (g.mode == MODE_ZEN) ? MODE_RUSH : MODE_ZEN;
                    start_game();
                    sfx_play(SFX_CHOP, 6);
                }
            }

            if (g.stun_timer > 0.0f) {
                g.stun_timer = fmaxf(0.0f, g.stun_timer - dt);
            }
            if (g.shake_timer > 0.0f) {
                g.shake_timer = fmaxf(0.0f, g.shake_timer - dt);
            }
            if (g.slash_flash > 0.0f) {
                g.slash_flash = fmaxf(0.0f, g.slash_flash - dt * 8.5f);
            }
            if (g.item_slide_in < 1.0f) {
                g.item_slide_in = fminf(1.0f, g.item_slide_in + dt * 9.0f);
            }

            /* Bomb auto-passes safely if player pauses cranking! */
            if (g.item_kind == ITEM_BOMB) {
                g.bomb_timer -= dt;
                if (g.bomb_timer <= 0.0f) {
                    spawn_popup((float)(KNIFE_X - 18), (float)(CUC_Y - 12), "SAFE!", C_GREEN);
                    spawn_next_item(false);
                }
            }

            /* Crank-cam knife motion: turning either direction drives chop cycles! */
            if (enc_delta != 0 && g.stun_timer <= 0.0f) {
                float step = (float)abs((int)enc_delta) * (6.2831853f / DETENTS_PER_CHOP);
                g.crank_phase += step;
                while (g.crank_phase >= 6.2831853f) {
                    g.crank_phase -= 6.2831853f;
                    trigger_chop(now_us);
                }
            }
            /* Fallback KEY1 button chop (or flick bomb) */
            if (k1_edge && g.stun_timer <= 0.0f) {
                if (g.item_kind == ITEM_BOMB) {
                    flick_bomb();
                } else {
                    g.crank_phase = 0.1f;
                    trigger_chop(now_us);
                }
            }

            /* Smooth knife height follows crank angle (0 at bottom chop, 1 at top) */
            float target_lift = 0.5f - 0.5f * cosf(g.crank_phase);
            if (g.slash_flash > 0.35f) target_lift = 0.0f;
            g.knife_lift += (target_lift - g.knife_lift) * fminf(1.0f, dt * 28.0f);

            update_cps(now_us);
            if (g.cps < 1.5f && g.fever) g.fever = false;

            /* Physics for flying slices & particles */
            for (int i = 0; i < MAX_SLICES; ++i) {
                if (!g.slices[i].active) continue;
                g.slices[i].x += g.slices[i].vx * dt;
                g.slices[i].y += g.slices[i].vy * dt;
                g.slices[i].vy += 420.0f * dt;
                g.slices[i].angle += g.slices[i].vangle * dt;
                if (g.slices[i].y > (float)(BOARD_Y + BOARD_H - 6) && g.slices[i].vy > 0.0f) {
                    g.slices[i].y = (float)(BOARD_Y + BOARD_H - 6);
                    g.slices[i].vy *= -0.42f;
                }
                if (g.slices[i].x > (float)(CANVAS_W + 16)) {
                    g.slices[i].active = false;
                }
            }
            for (int i = 0; i < MAX_PARTICLES; ++i) {
                if (!g.particles[i].active) continue;
                g.particles[i].x += g.particles[i].vx * dt;
                g.particles[i].y += g.particles[i].vy * dt;
                g.particles[i].vy += 380.0f * dt;
                g.particles[i].life -= dt;
                if (g.particles[i].life <= 0.0f) g.particles[i].active = false;
            }
            for (int i = 0; i < MAX_POPUPS; ++i) {
                if (!g.popups[i].active) continue;
                g.popups[i].y += g.popups[i].vy * dt;
                g.popups[i].life -= dt;
                if (g.popups[i].life <= 0.0f) g.popups[i].active = false;
            }

            if (g.mode == MODE_RUSH) {
                g.rush_time_left -= dt;
                if (g.rush_time_left <= 0.0f) {
                    g.rush_time_left = 0.0f;
                    if (g.score > g.best_rush) {
                        g.best_rush = g.score;
                    }
                    scores_save();
                    g.state = STATE_RESULT;
                    g.result_lock_t = 0.7f;
                    sfx_play(SFX_FINISH, 0);
                }
            }

            render_playing();
        } else { /* STATE_RESULT */
            if (g.result_lock_t > 0.0f) {
                g.result_lock_t -= dt;
            } else if (enc_click || k1_edge || abs((int)enc_delta) >= 4) {
                start_game();
            } else if (k2_long) {
                g.mode = MODE_ZEN;
                g.state = STATE_TITLE;
            }
            render_result();
        }

        update_encoder_rgb(dt);
        board_present();
        vTaskDelay(pdMS_TO_TICKS(16));
    }
}
