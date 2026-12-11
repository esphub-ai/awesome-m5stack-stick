#include "remote_app.hpp"

#include <M5GFX.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "eh_agent.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include "ble_central.hpp"
#include "ble_proto.hpp"
#include "hw_stick.hpp"

#if STICK_USE_M5UNIFIED
#include <M5Unified.h>
#endif

namespace {

static const char *TAG = "SC_REMOTE";

// Portrait 135x240, HAT end up. No PSRAM on the StickC Plus / Plus2, so the
// HUD is rendered in 24-row bands (2 x 6.3 KB) and streamed with DMA.
constexpr int W = 135;
constexpr int H = 240;
constexpr int BAND_H = 24;

#if STICK_USE_M5UNIFIED
M5GFX &g_display = M5.Display;  // brought up by M5.begin() in StickHW::init_display()
#else
M5GFX g_display;
#endif
M5Canvas g_band[2] = {M5Canvas(&g_display), M5Canvas(&g_display)};
StickHW g_hw;
remote::BleCentralClient g_ble;

bool g_manual_mode = false;
uint8_t g_local_expr = grok_ble::EXPR_IDLE;
StickInput g_last_in;
volatile bool g_req_mute_toggle = false;
volatile bool g_tilt_active = false;
bool g_tilt_enabled = true;            // user switch (A+B short press), persisted in NVS
volatile int8_t g_req_tilt = -1;       // CLI request: 0 = off, 1 = on

constexpr const char *NVS_NS = "sc_remote";
constexpr const char *NVS_KEY_TILT = "tilt_en";

void load_tilt_setting() {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    uint8_t v = 1;
    if (nvs_get_u8(h, NVS_KEY_TILT, &v) == ESP_OK) g_tilt_enabled = (v != 0);
    nvs_close(h);
}

void save_tilt_setting() {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, NVS_KEY_TILT, g_tilt_enabled ? 1 : 0);
    nvs_commit(h);
    nvs_close(h);
}

// ---------------------------------------------------------------------------
// Tilt control: used when no Mini JoyC answers but the built-in IMU works.
// Point the HAT end where StackChan should look: raise / lower the tip to look
// up / down, roll the wrist right / left to look right / left. The pose held
// when tilt mode starts (and at every Power-key click) is the neutral pose.
// A quick flick of the tip (pitch rate above NOD_FLICK_DPS) nods.
// ---------------------------------------------------------------------------
constexpr float kRad2Deg = 57.2957795f;
constexpr float TILT_DEAD_DEG = 4.0f;
constexpr float TILT_ROLL_FULL_DEG = 30.0f;
constexpr float TILT_ELEV_FULL_DEG = 25.0f;
constexpr float TILT_HOLD_DPS = 150.0f;  // faster motion (flicks, shakes) does not steer
constexpr float NOD_FLICK_DPS = 320.0f;

struct TiltCtl {
    bool active = false;
    bool have_ref = false;
    float settle_s = 0.0f;
    float ref_elev = 0.0f;
    float ref_roll = 0.0f;
    float x = 0.0f;  // filtered output, same convention as StickInput::x / y
    float y = 0.0f;
    float nod_cool_s = 0.0f;
};

float tilt_axis(float deg, float full_deg) {
    float m = fabsf(deg);
    if (m <= TILT_DEAD_DEG) return 0.0f;
    return std::copysign(std::min((m - TILT_DEAD_DEG) / (full_deg - TILT_DEAD_DEG), 1.0f), deg);
}

// Updates t.x / t.y from the IMU. Returns true when a nod flick was detected.
bool update_tilt(TiltCtl &t, const StickInput &in, float dt, bool recenter) {
    t.nod_cool_s = std::max(0.0f, t.nod_cool_s - dt);
    bool nod = false;
    if (t.have_ref && t.nod_cool_s <= 0.0f && fabsf(in.gx) > NOD_FLICK_DPS) {
        nod = true;
        t.nod_cool_s = 1.0f;
    }

    float n = sqrtf(in.ax * in.ax + in.ay * in.ay + in.az * in.az);
    bool steady = n > 0.6f && n < 1.5f && fabsf(in.gx) < TILT_HOLD_DPS && fabsf(in.gy) < TILT_HOLD_DPS &&
                  fabsf(in.gz) < TILT_HOLD_DPS;
    if (!steady) return nod;  // hold the last output through flicks and shakes

    float roll = asinf(std::clamp(-in.ax / n, -1.0f, 1.0f)) * kRad2Deg;  // + = rolled right
    float elev = atan2f(in.ay, in.az) * kRad2Deg;                        // + = HAT end raised
    if (recenter) {
        t.have_ref = false;
        t.settle_s = 1.0f;  // capture right away
    }
    if (!t.have_ref) {
        t.settle_s += dt;
        if (t.settle_s < 0.4f) return nod;
        t.ref_elev = elev;
        t.ref_roll = roll;
        t.have_ref = true;
        t.x = t.y = 0.0f;
    }
    float de = elev - t.ref_elev;
    if (de > 180.0f) de -= 360.0f;
    if (de < -180.0f) de += 360.0f;
    float tx = tilt_axis(roll - t.ref_roll, TILT_ROLL_FULL_DEG);
    float ty = tilt_axis(de, TILT_ELEV_FULL_DEG);
    // Rolled far onto its side, gravity leaves the Y-Z plane and the elevation angle is
    // meaningless; fade it out (full right needs only TILT_ROLL_FULL_DEG of roll).
    float yz = sqrtf(in.ay * in.ay + in.az * in.az) / n;
    ty *= std::clamp((yz - 0.35f) / 0.35f, 0.0f, 1.0f);
    float k = 1.0f - expf(-dt / 0.08f);
    t.x += (tx - t.x) * k;
    t.y += (ty - t.y) * k;
    return nod;
}

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

constexpr uint16_t C_BG      = rgb(7, 10, 18);
constexpr uint16_t C_BAR     = rgb(14, 20, 34);
constexpr uint16_t C_DIM     = rgb(48, 60, 84);
constexpr uint16_t C_FAINT   = rgb(30, 40, 58);
constexpr uint16_t C_LABEL   = rgb(110, 125, 145);
constexpr uint16_t C_TEXT    = rgb(170, 195, 220);
constexpr uint16_t C_LINK    = rgb(56, 220, 255);
constexpr uint16_t C_LINKTXT = rgb(160, 240, 255);
constexpr uint16_t C_WARN    = rgb(255, 200, 90);
constexpr uint16_t C_ERR     = rgb(255, 110, 90);

const char *ble_state_name(remote::BleState s) {
    switch (s) {
        case remote::BleState::SCANNING:    return "SCANNING";
        case remote::BleState::CONNECTING:  return "CONNECTING";
        case remote::BleState::DISCOVERING: return "DISCOVERING";
        case remote::BleState::READY:       return "READY";
        default:                            return "INIT";
    }
}

int cmd_remote(int argc, char **argv, eh_out_t *out) {
    if (argc >= 2) {
        if (strcmp(argv[1], "bootloader") == 0) {
            eh_outf(out, "entering EspHub Bootloader...\n");
            eh_enter_bootloader();
            return 0;
        }
        if (strcmp(argv[1], "tilt") == 0 && argc >= 3) {
            bool on = strcmp(argv[2], "on") == 0;
            if (!on && strcmp(argv[2], "off") != 0) {
                eh_outf(out, "usage: remote tilt on|off\n");
                return 1;
            }
            g_req_tilt = on ? 1 : 0;
            eh_outf(out, "tilt control %s requested\n", on ? "on" : "off");
            return 0;
        }
        if (strcmp(argv[1], "mute") == 0) {
            g_req_mute_toggle = true;
            eh_outf(out, "buzzer mute toggle requested\n");
            return 0;
        }
    }
    const StickInput in = g_last_in;
    eh_outf(out,
            "ble=%s rssi=%d expr=%s manual=%d joyc=%d fw=%u raw=(%d,%d) click=%d a=%d b=%d "
            "imu=%d tilt=%d tilt_en=%d bat=%umV usb=%d heap=%u min=%u largest=%u\n",
            ble_state_name(g_ble.state()), (int)g_ble.last_rssi(), grok_ble::expression_name(g_local_expr),
            g_manual_mode ? 1 : 0, in.joy_connected ? 1 : 0, in.joy_fw, in.raw_x, in.raw_y,
            in.btn_stick ? 1 : 0, in.btn_a ? 1 : 0, in.btn_b ? 1 : 0, in.imu_ok ? 1 : 0, g_tilt_active ? 1 : 0,
            g_tilt_enabled ? 1 : 0, in.bat_mv, in.usb_power ? 1 : 0,
            (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size(),
            (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    return 0;
}

uint16_t expr_accent(uint8_t expr) {
    switch (expr) {
        case grok_ble::EXPR_HAPPY:     return 0xFD40;  // tangerine
        case grok_ble::EXPR_WORKING:   return 0x92DF;  // violet
        case grok_ble::EXPR_THINKING:  return 0xCE79;  // silver
        case grok_ble::EXPR_CELEBRATE: return 0xF973;  // hot pink
        case grok_ble::EXPR_SURPRISED: return 0x671F;  // sky cyan
        case grok_ble::EXPR_ALERT:     return 0xF927;  // alert red
        case grok_ble::EXPR_NOTIFY:    return 0x143F;  // notify blue
        case grok_ble::EXPR_SLEEPING:  return 0x8B9F;  // lavender
        default:                       return 0xFFFF;  // grok white
    }
}

struct Frame {
    StickInput in;
    grok_ble::StatusPacket st;
    bool has_st = false;
    remote::BleState bs = remote::BleState::INIT;
    bool wink_l = false;
    bool wink_r = false;
    bool wifi = false;
    bool tilt = false;      // tilt control steering
    bool tilt_off = false;  // tilt available (IMU, no Mini JoyC) but switched off
    bool pwr_key = true;    // power key click usable (not on the StickS3)
    bool joyc_port = true;  // Mini JoyC HAT supported (not on the StickS3)
    float t = 0.0f;
    const char *toast = nullptr;
    float toast_k = 0.0f;
};

// One horizontal slice of the screen; all drawing uses screen coordinates.
struct Band {
    M5Canvas &c;
    int oy;
    int y(int v) const { return v - oy; }
    bool hit(int y0, int y1) const { return y1 >= oy && y0 < oy + BAND_H; }
};

void draw_status_bar(Band &b, const Frame &f) {
    if (!b.hit(0, 19)) return;
    M5Canvas &c = b.c;
    c.fillRect(0, b.y(0), W, 19, C_BAR);
    c.setFont(&fonts::Font0);
    c.setTextSize(1);
    c.setTextDatum(textdatum_t::middle_left);

    bool ready = (f.bs == remote::BleState::READY);
    if (ready) {
        c.fillSmoothCircle(8, b.y(9), 3, C_LINK);
        c.setTextColor(C_LINKTXT);
        c.drawString("LINKED", 15, b.y(10));
    } else {
        uint8_t p = (uint8_t)(120 + 120 * sinf(f.t * 5.0f));
        c.fillSmoothCircle(8, b.y(9), 3, rgb(p, (uint8_t)(p * 0.7f), 20));
        c.setTextColor(C_WARN);
        c.drawString(f.bs == remote::BleState::SCANNING ? "SCAN..." : "CONN...", 15, b.y(10));
    }

    c.setTextDatum(textdatum_t::middle_right);
    c.setTextColor(g_manual_mode ? rgb(255, 195, 70) : rgb(120, 210, 150));
    c.drawString(g_manual_mode ? "MAN" : "AUTO", 98, b.y(10));
    c.fillSmoothCircle(104, b.y(9), 3, f.wifi ? rgb(60, 220, 120) : rgb(70, 75, 90));

    // Battery
    int bx = 110, by = 5;
    c.drawRoundRect(bx, b.y(by), 20, 10, 2, C_LABEL);
    c.fillRect(bx + 20, b.y(by + 3), 2, 4, C_LABEL);
    if (f.in.bat_mv > 0) {
        float pct = (f.in.bat_mv - 3300.0f) / (4150.0f - 3300.0f);
        pct = std::clamp(pct, 0.0f, 1.0f);
        uint16_t col = f.in.charging ? C_LINK : (pct > 0.5f ? rgb(80, 220, 120) : pct > 0.2f ? C_WARN : C_ERR);
        int w = std::max(1, (int)lroundf(pct * 16.0f));
        c.fillRect(bx + 2, b.y(by + 2), w, 6, col);
    }
}

void draw_face(Band &b, const Frame &f, uint8_t expr, uint16_t accent) {
    if (!b.hit(30, 118)) return;
    M5Canvas &c = b.c;
    constexpr int CX = 67, CY = 74;

    if (expr == grok_ble::EXPR_THINKING) {
        for (int i = 0; i < 3; ++i) {
            float ph = sinf(f.t * 5.0f - i * 0.9f);
            int r = 8 + (int)lroundf(ph * 2.0f);
            c.fillSmoothCircle(CX - 30 + i * 30, b.y(CY - (int)lroundf(ph * 3.0f)), r, TFT_WHITE);
        }
        return;
    }
    if (expr == grok_ble::EXPR_ALERT) {
        c.fillSmoothRoundRect(CX - 6, b.y(CY - 34), 13, 42, 6, accent);
        c.fillSmoothCircle(CX, b.y(CY + 22), 8, accent);
        return;
    }

    // Solid Grok body + high-contrast eyes that follow the neck stick.
    c.fillSmoothCircle(CX, b.y(CY), 34, accent);
    uint16_t eye = (expr == grok_ble::EXPR_IDLE) ? TFT_BLACK : TFT_WHITE;
    int ex0 = CX + (int)lroundf(f.in.x * 9.0f);
    int ey0 = CY - 3 - (int)lroundf(f.in.y * 7.0f);
    bool blink = fmodf(f.t, 3.7f) < 0.11f;

    auto draw_eye = [&](int ex, int ey, bool closed) {
        if (closed || blink || expr == grok_ble::EXPR_SLEEPING) {
            c.fillSmoothRoundRect(ex - 7, b.y(ey - 2), 14, 4, 2, eye);
            return;
        }
        if (expr == grok_ble::EXPR_HAPPY || expr == grok_ble::EXPR_CELEBRATE) {
            c.fillSmoothCircle(ex, b.y(ey + 1), 7, eye);
            c.fillSmoothCircle(ex, b.y(ey + 6), 6, accent);
            return;
        }
        int ew = (expr == grok_ble::EXPR_SURPRISED) ? 10 : 7;
        int eh = (expr == grok_ble::EXPR_SURPRISED) ? 20 : 15;
        c.fillSmoothRoundRect(ex - ew / 2, b.y(ey - eh / 2), ew, eh, ew / 2, eye);
    };
    draw_eye(ex0 - 11, ey0, f.wink_l);
    draw_eye(ex0 + 11, ey0, f.wink_r);

    if (expr == grok_ble::EXPR_NOTIFY) {
        c.fillSmoothCircle(CX + 26, b.y(CY - 25), 9, C_BG);
        c.fillSmoothCircle(CX + 26, b.y(CY - 25), 7, rgb(30, 139, 240));
    }
    if (expr == grok_ble::EXPR_SLEEPING) {
        c.setFont(&fonts::Font0);
        c.setTextSize(1);
        c.setTextDatum(textdatum_t::middle_center);
        c.setTextColor(accent);
        float zt = fmodf(f.t, 2.0f);
        c.drawString("z", CX + 30 + (int)(zt * 4), b.y(CY - 28 - (int)(zt * 6)));
    }
}

void draw_banner(Band &b, const Frame &f, uint8_t expr, uint16_t accent) {
    M5Canvas &c = b.c;
    if (b.hit(118, 138)) {
        c.setFont(&fonts::FreeSansBold9pt7b);
        c.setTextSize(1);
        c.setTextDatum(textdatum_t::middle_center);
        c.setTextColor(accent);
        c.drawString(grok_ble::expression_name(expr), W / 2, b.y(128));
    }
    if (b.hit(140, 152)) {
        c.setFont(&fonts::Font0);
        c.setTextSize(1);
        c.setTextDatum(textdatum_t::middle_center);
        if (f.toast && f.toast_k > 0.0f) {
            uint8_t k = (uint8_t)(255 * std::min(1.0f, f.toast_k * 2.0f));
            c.setTextColor(rgb(k, (uint8_t)(k * 0.85f), (uint8_t)(k * 0.45f)));
            c.drawString(f.toast, W / 2, b.y(146));
        } else if (f.bs != remote::BleState::READY) {
            c.setTextColor(C_LABEL);
            c.drawString(grok_ble::kDeviceName, W / 2, b.y(146));
        }
    }
}

void draw_stick(Band &b, const Frame &f, uint16_t accent) {
    if (!b.hit(156, 214)) return;
    M5Canvas &c = b.c;
    constexpr int SX = 67, SY = 185, R = 25;

    c.fillSmoothCircle(SX, b.y(SY), R, f.in.btn_stick ? accent : C_DIM);
    c.fillSmoothCircle(SX, b.y(SY), R - 2, C_BG);
    c.drawFastHLine(SX - 6, b.y(SY), 13, C_FAINT);
    c.drawFastVLine(SX, b.y(SY - 6), 13, C_FAINT);

    c.setFont(&fonts::Font0);
    c.setTextSize(1);
    c.setTextDatum(textdatum_t::middle_center);
    if (f.tilt_off) {
        c.setTextColor(C_LABEL);
        c.drawString("TILT", SX, b.y(SY - 5));
        c.drawString("OFF", SX, b.y(SY + 6));
    } else if (!f.in.joy_connected && !f.tilt && f.joyc_port) {
        c.setTextColor(C_ERR);
        c.drawString("JOYC", SX, b.y(SY - 5));
        c.drawString((f.in.joy_bus & 2) ? "SCL LOW" : (f.in.joy_bus & 1) ? "SDA LOW" : "NO ACK", SX, b.y(SY + 6));
    } else if (!f.in.joy_connected && !f.tilt) {
        c.setTextColor(f.in.imu_ok ? C_LABEL : C_ERR);
        c.drawString(f.in.imu_ok ? "TILT" : "NO", SX, b.y(SY - 5));
        c.drawString(f.in.imu_ok ? "..." : "IMU", SX, b.y(SY + 6));
    } else {
        int px = SX + (int)lroundf(f.in.x * 17.0f);
        int py = SY - (int)lroundf(f.in.y * 17.0f);
        uint16_t dot = f.tilt ? C_LINK : (f.in.btn_stick ? (uint16_t)TFT_YELLOW : accent);
        c.fillSmoothCircle(px, b.y(py), f.in.btn_stick ? 6 : 5, dot);
    }

    // Neck telemetry reported by StackChan
    bool tele = (f.bs == remote::BleState::READY) && f.has_st;
    char buf[8];
    c.setTextColor(C_LABEL);
    c.drawString("YAW", 17, b.y(SY - 7));
    c.drawString("PIT", 118, b.y(SY - 7));
    c.setTextColor(C_TEXT);
    snprintf(buf, sizeof(buf), tele ? "%d" : "--", (int)f.st.yaw_deg);
    c.drawString(buf, 17, b.y(SY + 6));
    snprintf(buf, sizeof(buf), tele ? "%d" : "--", (int)f.st.pitch_deg);
    c.drawString(buf, 118, b.y(SY + 6));
}

void draw_hints(Band &b, const Frame &f) {
    if (!b.hit(214, 240)) return;
    M5Canvas &c = b.c;
    c.setFont(&fonts::Font0);
    c.setTextSize(1);
    c.setTextDatum(textdatum_t::middle_center);
    c.setTextColor(C_LABEL);
    c.drawString("A next    B spin", W / 2, b.y(221));
    const char *hint;
    if (f.pwr_key) {
        hint = f.tilt ? "Pwr center  A+B off" : f.tilt_off ? "A+B tilt  Pwr theme" : "Click nod  Pwr theme";
    } else {  // StickS3: switching tilt back on re-centres it
        hint = f.tilt ? "Nod flick  A+B off" : f.tilt_off ? "A+B tilt on" : "";
    }
    c.drawString(hint, W / 2, b.y(233));
}

void render(const Frame &f) {
    bool ready = (f.bs == remote::BleState::READY);
    uint8_t expr = (ready && f.has_st && f.st.expr_id < grok_ble::EXPR_COUNT) ? f.st.expr_id : g_local_expr;
    uint16_t accent = expr_accent(expr);

    g_display.startWrite();
    for (int i = 0; i < H / BAND_H; ++i) {
        M5Canvas &c = g_band[i & 1];
        Band b{c, i * BAND_H};
        c.fillScreen(C_BG);
        draw_status_bar(b, f);
        draw_face(b, f, expr, accent);
        draw_banner(b, f, expr, accent);
        draw_stick(b, f, accent);
        draw_hints(b, f);
        // The other band buffer may still be streaming; one DMA transfer at a time.
        g_display.waitDMA();
        g_display.pushImageDMA(0, i * BAND_H, W, BAND_H, (const lgfx::swap565_t *)c.getBuffer());
    }
    g_display.waitDMA();
    g_display.endWrite();
}

void log_heap(const char *when) {
    ESP_LOGI(TAG, "heap %s: free=%u min=%u largest=%u", when, (unsigned)esp_get_free_heap_size(),
             (unsigned)esp_get_minimum_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}

void remote_task(void *arg) {
    (void)arg;
    g_hw.init_display(g_display);
    g_display.setRotation(0);
    g_display.setBrightness(200);
    g_display.fillScreen(C_BG);
    ESP_LOGI(TAG, "display %dx%d board=%d", (int)g_display.width(), (int)g_display.height(),
             (int)g_display.getBoard());
    if (g_display.width() != W || g_display.height() != H) {
        ESP_LOGW(TAG, "unexpected panel size; this HUD targets the 135x240 Stick panels");
    }

    for (auto &c : g_band) {
        c.setColorDepth(16);
        c.setPsram(false);
        if (!c.createSprite(W, BAND_H)) {
            ESP_LOGE(TAG, "failed to allocate %dx%d band buffer", W, BAND_H);
            vTaskDelete(nullptr);
            return;
        }
    }

    g_hw.init();
    g_ble.init();
    ESP_LOGI(TAG, "%s StackChan remote running", StickHW::board_name());
    log_heap("after init");
    load_tilt_setting();
    ESP_LOGI(TAG, "tilt control %s (A+B short press toggles)", g_tilt_enabled ? "enabled" : "disabled");

    int64_t prev_us = esp_timer_get_time();
    int64_t last_tx_us = 0;
    float time_s = 0.0f;
    bool heap_logged = false;

    float a_hold = 0.0f, b_hold = 0.0f, k_hold = 0.0f;
    bool a_wink = false, b_wink = false, k_long = false;
    bool combo = false;
    float combo_s = 0.0f;
    float combo_peak_s = 0.0f;
    bool boot_fired = false;
    bool prev_ready = false;

    const char *toast = nullptr;
    float toast_s = 0.0f;

    uint8_t pkt_seq = 0;
    uint8_t action_seq = 0;
    uint8_t pending_action = grok_ble::ACT_NONE;
    TiltCtl tilt;
    float last_status_s = 0.0f;

    while (true) {
        int64_t now_us = esp_timer_get_time();
        float dt = (float)(now_us - prev_us) / 1000000.0f;
        prev_us = now_us;
        dt = std::clamp(dt, 0.002f, 0.05f);
        time_s += dt;
        uint32_t dt_ms = std::max<uint32_t>(1, (uint32_t)(dt * 1000.0f));

        if (g_req_mute_toggle) {
            g_req_mute_toggle = false;
            g_hw.set_muted(!g_hw.is_muted());
        }
        if (time_s - last_status_s >= 10.0f) {
            last_status_s = time_s;
            const StickInput &li = g_last_in;
            ESP_LOGI(TAG, "status: ble=%s joyc=%d imu=%d tilt=%d/%d a=(%.2f,%.2f,%.2f) out=(%.2f,%.2f)",
                     ble_state_name(g_ble.state()), li.joy_connected ? 1 : 0, li.imu_ok ? 1 : 0,
                     g_tilt_active ? 1 : 0, g_tilt_enabled ? 1 : 0, li.ax, li.ay, li.az, tilt.x, tilt.y);
        }
        if (!heap_logged && time_s > 15.0f) {
            heap_logged = true;
            log_heap("after 15s");
        }

        StickInput in;
        g_hw.poll(in, dt_ms);
        g_last_in = in;

        bool immediate_tx = false;
        auto fire = [&](uint8_t act, const char *msg) {
            pending_action = act;
            action_seq++;
            toast = msg;
            toast_s = 0.9f;
            immediate_tx = true;
        };

        // No working Mini JoyC: steer with the built-in IMU instead (switches back automatically).
        int8_t req_tilt = g_req_tilt;
        if (req_tilt >= 0) {
            g_req_tilt = -1;
            if ((req_tilt == 1) != g_tilt_enabled) {
                g_tilt_enabled = (req_tilt == 1);
                save_tilt_setting();
                g_hw.play_sfx(SFX_MODE);
                if (!(in.imu_ok && !in.joy_connected)) {
                    toast = g_tilt_enabled ? "TILT ON" : "TILT OFF";
                    toast_s = 1.5f;
                }
            }
        }
        bool tilt_now = g_tilt_enabled && in.imu_ok && !in.joy_connected && time_s > 1.0f;
        if (tilt_now != tilt.active) {
            tilt = TiltCtl{};
            tilt.active = tilt_now;
            g_tilt_active = tilt_now;
            if (tilt_now) {
                toast = "TILT ON";
                toast_s = 1.5f;
                ESP_LOGI(TAG, "tilt control on (no Mini JoyC)");
            } else if (in.joy_connected) {
                toast = "JOYSTICK";
                toast_s = 1.5f;
                g_hw.play_sfx(SFX_MODE);
                ESP_LOGI(TAG, "Mini JoyC found: tilt control off");
            } else {
                toast = "TILT OFF";
                toast_s = 1.5f;
                ESP_LOGI(TAG, "tilt control switched off");
            }
        }
        if (tilt.active) {
            if (update_tilt(tilt, in, dt, in.pwr_click)) {
                fire(grok_ble::ACT_NOD, "NOD + MORPH");
                g_hw.flash_led(60, 240, 130, 0.25f);
                g_hw.play_sfx(SFX_NOD);
            }
            in.x = tilt.x;
            in.y = tilt.y;
        }

        // A + B together: hold 2.5 s for EspHub Bootloader; never triggers A/B actions.
        if (in.btn_a && in.btn_b) combo = true;
        if (combo) {
            if (a_wink || b_wink) immediate_tx = true;
            a_hold = b_hold = 0.0f;
            a_wink = b_wink = false;
            if (in.btn_a && in.btn_b) {
                combo_s += dt;
                combo_peak_s = std::max(combo_peak_s, combo_s);
                if (combo_s >= 2.5f && !boot_fired) {
                    boot_fired = true;
                    g_hw.play_sfx(SFX_BOOT);
                    ESP_LOGW(TAG, "A+B held: entering EspHub Bootloader");
                    eh_enter_bootloader();
                }
            } else {
                combo_s = 0.0f;
            }
            if (!in.btn_a && !in.btn_b) {
                // Short A+B (released within 1 s): switch tilt control on / off.
                if (!boot_fired && combo_peak_s < 1.0f && in.imu_ok && !in.joy_connected) {
                    g_req_tilt = g_tilt_enabled ? 0 : 1;
                }
                combo = false;
                combo_s = 0.0f;
                combo_peak_s = 0.0f;
                boot_fired = false;
            }
        } else {
            // A (front): short = next expression, hold = left-eye wink
            if (in.btn_a) {
                a_hold += dt;
                if (a_hold >= 0.32f && !a_wink) {
                    a_wink = true;
                    g_hw.flash_led(255, 80, 190, 0.30f);
                    g_hw.play_sfx(SFX_WINK);
                    immediate_tx = true;
                }
            } else {
                if (a_hold > 0.0f && !a_wink) {
                    g_local_expr = (uint8_t)((g_local_expr + 1u) % grok_ble::EXPR_COUNT);
                    fire(grok_ble::ACT_EXPR_NEXT, "NEXT");
                    g_hw.flash_led(255, 190, 50);
                    g_hw.play_sfx(SFX_EXPR);
                } else if (a_wink) {
                    immediate_tx = true;
                }
                a_hold = 0.0f;
                a_wink = false;
            }

            // B (side): short = 3D tumble + wiggle, hold = right-eye wink
            if (in.btn_b) {
                b_hold += dt;
                if (b_hold >= 0.32f && !b_wink) {
                    b_wink = true;
                    g_hw.flash_led(255, 80, 190, 0.30f);
                    g_hw.play_sfx(SFX_WINK);
                    immediate_tx = true;
                }
            } else {
                if (b_hold > 0.0f && !b_wink) {
                    fire(grok_ble::ACT_BOUNCE_WIGGLE, "SPIN!");
                    g_hw.flash_led(80, 220, 255, 0.35f);
                    g_hw.play_sfx(SFX_SPIN);
                } else if (b_wink) {
                    immediate_tx = true;
                }
                b_hold = 0.0f;
                b_wink = false;
            }
        }
        if (a_wink) g_hw.flash_led(255, 80, 190, 0.10f);
        if (b_wink) g_hw.flash_led(255, 80, 190, 0.10f);

        // Stick click: short = nod + shape morph, hold 0.6 s = AUTO / MANUAL
        if (in.btn_stick) {
            k_hold += dt;
            if (k_hold >= 0.6f && !k_long) {
                k_long = true;
                g_manual_mode = !g_manual_mode;
                toast = g_manual_mode ? "MANUAL" : "AUTO";
                toast_s = 0.9f;
                g_hw.flash_led(255, 180, 40, 0.25f);
                g_hw.play_sfx(SFX_MODE);
                immediate_tx = true;
            }
        } else {
            if (k_hold > 0.0f && !k_long) {
                fire(grok_ble::ACT_NOD, "NOD + MORPH");
                g_hw.flash_led(60, 240, 130, 0.25f);
                g_hw.play_sfx(SFX_NOD);
            }
            k_hold = 0.0f;
            k_long = false;
        }

        // Power key click: next colour theme + blink + re-centre
        if (in.pwr_click) {
            fire(grok_ble::ACT_CENTER_HOME, "THEME");
            g_hw.flash_led(120, 220, 255);
            g_hw.play_sfx(SFX_THEME);
        }

        grok_ble::StatusPacket st = {};
        bool has_st = g_ble.get_status(st);
        if (has_st && st.expr_id < grok_ble::EXPR_COUNT) {
            g_local_expr = st.expr_id;
        }

        bool ready = g_ble.is_ready();
        if (ready && !prev_ready) {
            g_hw.play_sfx(SFX_LINK);
            g_hw.flash_led(56, 220, 255, 0.5f);
            immediate_tx = true;
        } else if (!ready && prev_ready) {
            g_hw.play_sfx(SFX_UNLINK);
        }
        prev_ready = ready;
        if (ready) {
            g_hw.set_ambient(0, 5, 9);
        } else {
            uint8_t p = (uint8_t)(6 + 6 * sinf(time_s * 4.0f));
            g_hw.set_ambient(p, (uint8_t)(p / 2), 0);
        }

        // ~33 Hz control stream, or immediately on button events.
        if (ready && (immediate_tx || (now_us - last_tx_us) >= 30000LL)) {
            last_tx_us = now_us;
            grok_ble::CtrlPacket pkt = {};
            pkt.seq = ++pkt_seq;
            // Protocol (shared with the AtomS3R remote): pan_x > 0 = right, tilt_y > 0 = down.
            pkt.pan_x = (int8_t)std::clamp((int)lroundf(in.x * 100.0f), -100, 100);
            pkt.tilt_y = (int8_t)std::clamp((int)lroundf(-in.y * 100.0f), -100, 100);
            pkt.gaze_x = 0;  // single stick: StackChan's eyes follow the neck
            pkt.gaze_y = 0;
            pkt.buttons = (a_wink ? grok_ble::BTN_WINK_LEFT : 0) |
                          (b_wink ? grok_ble::BTN_WINK_RIGHT : 0) |
                          (g_manual_mode ? grok_ble::BTN_MANUAL_MODE : 0) |
                          (in.btn_stick ? grok_ble::BTN_L3_HELD : 0);
            pkt.expr_cmd = 0xFF;
            pkt.action_cmd = pending_action;
            pkt.action_seq = action_seq;
            g_ble.send_ctrl(pkt);
        }

        if (toast_s > 0.0f) toast_s -= dt;

        Frame f;
        f.in = in;
        f.st = st;
        f.has_st = has_st;
        f.bs = g_ble.state();
        f.wink_l = a_wink;
        f.wink_r = b_wink;
        f.wifi = eh_connected();
        f.tilt = tilt.active;
        f.tilt_off = in.imu_ok && !in.joy_connected && !g_tilt_enabled;
        f.pwr_key = StickHW::has_power_key();
        f.joyc_port = StickHW::has_joyc_port();
        f.t = time_s;
        f.toast = toast;
        f.toast_k = toast_s;
        render(f);

        int64_t spent_ms = (esp_timer_get_time() - now_us) / 1000LL;
        int delay_ms = std::max(2, 20 - (int)spent_ms);
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
}

}  // namespace

extern "C" void stackchan_remote_start(void) {
    eh_cmd_register("remote", "StackChan Stick remote (status|mute|tilt on|off|bootloader)", cmd_remote);
    xTaskCreatePinnedToCore(remote_task, "sc_remote", 10240, nullptr, 5, nullptr, 1);
}
