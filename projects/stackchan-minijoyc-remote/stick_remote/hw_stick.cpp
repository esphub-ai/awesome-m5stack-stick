#include "hw_stick.hpp"

#include <M5GFX.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "HW_STICK";

// ---------------------------------------------------------------------------
// Pins (M5StickC Plus)
// ---------------------------------------------------------------------------
static constexpr gpio_num_t BTN_A_GPIO  = GPIO_NUM_37;  // front M5 key, external pull-up
static constexpr gpio_num_t BTN_B_GPIO  = GPIO_NUM_39;  // side key, external pull-up
static constexpr gpio_num_t BUZZER_GPIO = GPIO_NUM_2;   // passive buzzer

// AXP192 shares the internal bus with the display backlight (M5GFX uses I2C_NUM_1).
static constexpr int AXP_I2C_PORT = 1;
static constexpr uint8_t AXP_ADDR = 0x34;
static constexpr uint32_t AXP_FREQ = 400000;

// MPU6886 IMU on the internal bus (StickC Plus 1.1; some units have none).
static constexpr uint8_t IMU_ADDR = 0x68;
static constexpr uint8_t IMU_WHOAMI_MPU6886 = 0x19;
static constexpr float IMU_ACCEL_LSB_PER_G = 8192.0f;   // +-4 g
static constexpr float IMU_GYRO_LSB_PER_DPS = 32.8f;    // +-1000 dps

// Mini JoyC HAT: SDA = G0, SCL = G26. Must not share I2C_NUM_1 with the AXP192.
static constexpr int JOY_I2C_PORT = 0;
static constexpr int JOY_SDA_GPIO = 0;
static constexpr int JOY_SCL_GPIO = 26;
static constexpr uint8_t JOY_ADDR = 0x54;
static constexpr uint32_t JOY_FREQ = 100000;

static constexpr uint8_t REG_POS_X  = 0x10;  // int16 LE, -512..511
static constexpr uint8_t REG_POS_Y  = 0x12;
static constexpr uint8_t REG_BUTTON = 0x30;  // raw pin, 0 = pressed
static constexpr uint8_t REG_LED    = 0x40;  // R, G, B (only a 4-byte write is accepted)
static constexpr uint8_t REG_FW_VER = 0xFE;

static uint32_t now_ms() {
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

// ---------------------------------------------------------------------------
// Mini JoyC poller (own task on core 0)
//
// The STM32 firmware answers one register per write and debounces the stick
// click inside its I2C handler (a busy loop), so a register write that comes
// right after the button read can be NACKed. Read X, Y and the button in turn
// with short gaps, and tolerate isolated NACKs.
// ---------------------------------------------------------------------------
namespace {

std::atomic<bool> s_joy_ok{false};
std::atomic<uint8_t> s_joy_fw{0};
std::atomic<uint8_t> s_joy_bus{0};
std::atomic<int16_t> s_joy_x{0};
std::atomic<int16_t> s_joy_y{0};
std::atomic<bool> s_joy_btn{false};
std::atomic<uint32_t> s_led_rgb{0};

bool joy_read(uint8_t reg, uint8_t *buf, uint8_t len) {
    if (!lgfx::i2c::transactionWrite(JOY_I2C_PORT, JOY_ADDR, &reg, 1, JOY_FREQ).has_value()) {
        return false;
    }
    return lgfx::i2c::transactionRead(JOY_I2C_PORT, JOY_ADDR, buf, len, JOY_FREQ).has_value();
}

bool joy_write_led(uint32_t rgb) {
    uint8_t buf[4] = {REG_LED, (uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb};
    return lgfx::i2c::transactionWrite(JOY_I2C_PORT, JOY_ADDR, buf, sizeof(buf), JOY_FREQ).has_value();
}

void i2c_scan(int sda, int scl) {
    lgfx::i2c::release(JOY_I2C_PORT);
    if (!lgfx::i2c::init(JOY_I2C_PORT, sda, scl).has_value()) {
        ESP_LOGW(TAG, "I2C scan SDA=G%d SCL=G%d: init failed", sda, scl);
        return;
    }
    char found[96] = "";
    size_t n = 0;
    uint32_t t0 = now_ms();
    for (int addr = 0x08; addr <= 0x77; ++addr) {
        bool ack = lgfx::i2c::beginTransaction(JOY_I2C_PORT, addr, JOY_FREQ).has_value() &&
                   lgfx::i2c::endTransaction(JOY_I2C_PORT).has_value();
        if (ack && n + 6 < sizeof(found)) n += snprintf(found + n, sizeof(found) - n, " 0x%02X", addr);
    }
    ESP_LOGW(TAG, "I2C scan SDA=G%d SCL=G%d (%u ms):%s", sda, scl, (unsigned)(now_ms() - t0), n ? found : " none");
}

void joy_task(void *arg) {
    (void)arg;
    if (!lgfx::i2c::init(JOY_I2C_PORT, JOY_SDA_GPIO, JOY_SCL_GPIO).has_value()) {
        ESP_LOGE(TAG, "Mini JoyC I2C init failed (SDA=%d SCL=%d)", JOY_SDA_GPIO, JOY_SCL_GPIO);
        vTaskDelete(nullptr);
        return;
    }

    int fails = 0;
    uint32_t led_written = 0xFFFFFFFFu;
    uint8_t phase = 0;
    bool warned = false;
    uint32_t absent_polls = 0;

    while (true) {
        if (!s_joy_ok.load()) {
            uint8_t ver = 0;
            if (joy_read(REG_FW_VER, &ver, 1)) {
                s_joy_fw = ver;
                s_joy_ok = true;
                fails = 0;
                led_written = 0xFFFFFFFFu;
                warned = false;
                s_joy_bus = 0;
                ESP_LOGI(TAG, "Mini JoyC detected at 0x%02X (FW v%u)", JOY_ADDR, ver);
            } else {
                if (!warned) {
                    warned = true;
                    ESP_LOGW(TAG, "Mini JoyC not responding at 0x%02X (SDA=G%d SCL=G%d)",
                             JOY_ADDR, JOY_SDA_GPIO, JOY_SCL_GPIO);
                    i2c_scan(JOY_SDA_GPIO, JOY_SCL_GPIO);
                    i2c_scan(JOY_SCL_GPIO, JOY_SDA_GPIO);
                    i2c_scan(32, 33);  // Grove port
                    lgfx::i2c::release(JOY_I2C_PORT);
                    lgfx::i2c::init(JOY_I2C_PORT, JOY_SDA_GPIO, JOY_SCL_GPIO);
                }
                // Idle bus levels tell "nothing attached" (both high) from a HAT that holds a line low.
                uint8_t bus = (gpio_get_level((gpio_num_t)JOY_SDA_GPIO) ? 0 : 1) |
                              (gpio_get_level((gpio_num_t)JOY_SCL_GPIO) ? 0 : 2);
                s_joy_bus = bus;
                if (++absent_polls % 20 == 1) {
                    ESP_LOGW(TAG, "Mini JoyC absent: SDA(G%d)=%s SCL(G%d)=%s", JOY_SDA_GPIO,
                             (bus & 1) ? "LOW" : "high", JOY_SCL_GPIO, (bus & 2) ? "LOW" : "high");
                }
                vTaskDelay(pdMS_TO_TICKS(500));
                continue;
            }
        }

        bool ok = true;
        uint8_t d[2] = {};
        switch (phase) {
            case 0:
                ok = joy_read(REG_POS_X, d, 2);
                if (ok) s_joy_x = (int16_t)(d[0] | (d[1] << 8));
                break;
            case 1:
                ok = joy_read(REG_POS_Y, d, 2);
                if (ok) s_joy_y = (int16_t)(d[0] | (d[1] << 8));
                break;
            case 2:
                ok = joy_read(REG_BUTTON, d, 1);
                if (ok) s_joy_btn = (d[0] == 0);
                break;
            default: {
                uint32_t want = s_led_rgb.load();
                if (want != led_written) {
                    ok = joy_write_led(want);
                    if (ok) led_written = want;
                }
                break;
            }
        }
        phase = (uint8_t)((phase + 1) & 3);

        if (ok) {
            fails = 0;
        } else if (++fails >= 8) {
            ESP_LOGW(TAG, "Mini JoyC lost (8 consecutive I2C errors)");
            s_joy_ok = false;
            s_joy_x = 0;
            s_joy_y = 0;
            s_joy_btn = false;
        }

        // Give the STM32 time to leave its button debounce loop.
        vTaskDelay(pdMS_TO_TICKS(phase == 3 ? 3 : 2));
    }
}

float norm_axis(int16_t raw) {
    float v = (float)raw / 470.0f;
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;
    constexpr float kDead = 0.12f;
    if (fabsf(v) < kDead) return 0.0f;
    float s = (fabsf(v) - kDead) / (1.0f - kDead);
    return (v < 0.0f) ? -s : s;
}

}  // namespace

// ---------------------------------------------------------------------------
// StickHW
// ---------------------------------------------------------------------------
void StickHW::init() {
    gpio_config_t btn_cfg = {};
    btn_cfg.pin_bit_mask = (1ULL << BTN_A_GPIO) | (1ULL << BTN_B_GPIO);
    btn_cfg.mode = GPIO_MODE_INPUT;
    btn_cfg.pull_up_en = GPIO_PULLUP_DISABLE;  // input-only pins, pulled up on the board
    btn_cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    btn_cfg.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&btn_cfg);

    // AXP192 is already initialised on I2C_NUM_1 by M5GFX (backlight).
    auto status = lgfx::i2c::readRegister8(AXP_I2C_PORT, AXP_ADDR, 0x00, AXP_FREQ);
    axp_ok_ = status.has_value();
    if (axp_ok_) {
        auto r10 = lgfx::i2c::readRegister8(AXP_I2C_PORT, AXP_ADDR, 0x10, AXP_FREQ);
        auto r12 = lgfx::i2c::readRegister8(AXP_I2C_PORT, AXP_ADDR, 0x12, AXP_FREQ);
        ESP_LOGI(TAG, "AXP192 ready: REG00=0x%02X REG10=0x%02X REG12=0x%02X", status.value(),
                 r10.has_value() ? r10.value() : 0xFF, r12.has_value() ? r12.value() : 0xFF);
    } else {
        ESP_LOGW(TAG, "AXP192 not responding");
    }
    {  // DIAG: same scan method on the internal bus (expect 0x34 AXP192, 0x51 RTC, 0x68 IMU)
        char found[96] = "";
        size_t n = 0;
        for (int addr = 0x08; addr <= 0x77; ++addr) {
            bool ack = lgfx::i2c::beginTransaction(AXP_I2C_PORT, addr, 100000).has_value() &&
                       lgfx::i2c::endTransaction(AXP_I2C_PORT).has_value();
            if (ack && n + 6 < sizeof(found)) n += snprintf(found + n, sizeof(found) - n, " 0x%02X", addr);
        }
        ESP_LOGW(TAG, "DIAG internal I2C scan:%s", n ? found : " none");
    }
    {  // DIAG: HAT bus idle levels, before and after powering the PDM mic (AXP192 LDOio0; mic CLK = G0)
        auto lines = [](const char *when) {
            gpio_config_t c = {};
            c.pin_bit_mask = (1ULL << JOY_SDA_GPIO) | (1ULL << JOY_SCL_GPIO);
            c.mode = GPIO_MODE_INPUT;
            c.pull_up_en = GPIO_PULLUP_ENABLE;
            c.pull_down_en = GPIO_PULLDOWN_DISABLE;
            c.intr_type = GPIO_INTR_DISABLE;
            gpio_config(&c);
            vTaskDelay(pdMS_TO_TICKS(5));
            int up_sda = gpio_get_level((gpio_num_t)JOY_SDA_GPIO), up_scl = gpio_get_level((gpio_num_t)JOY_SCL_GPIO);
            c.pull_up_en = GPIO_PULLUP_DISABLE;
            c.pull_down_en = GPIO_PULLDOWN_ENABLE;
            gpio_config(&c);
            vTaskDelay(pdMS_TO_TICKS(5));
            int dn_sda = gpio_get_level((gpio_num_t)JOY_SDA_GPIO), dn_scl = gpio_get_level((gpio_num_t)JOY_SCL_GPIO);
            c.pull_up_en = GPIO_PULLUP_ENABLE;
            c.pull_down_en = GPIO_PULLDOWN_DISABLE;
            gpio_config(&c);
            ESP_LOGW(TAG, "DIAG %s: pull-up G0=%d G26=%d | pull-down G0=%d G26=%d", when, up_sda, up_scl, dn_sda,
                     dn_scl);
        };
        auto r90 = lgfx::i2c::readRegister8(AXP_I2C_PORT, AXP_ADDR, 0x90, AXP_FREQ);
        auto r91 = lgfx::i2c::readRegister8(AXP_I2C_PORT, AXP_ADDR, 0x91, AXP_FREQ);
        uint8_t v90 = r90.has_value() ? r90.value() : 0xFF, v91 = r91.has_value() ? r91.value() : 0xFF;
        ESP_LOGW(TAG, "DIAG AXP192 REG90=0x%02X REG91=0x%02X", v90, v91);
        lines("mic off");
        if (r90.has_value() && r91.has_value()) {
            lgfx::i2c::writeRegister8(AXP_I2C_PORT, AXP_ADDR, 0x91, (uint8_t)((v91 & 0x0F) | 0xF0), 0, AXP_FREQ);
            lgfx::i2c::writeRegister8(AXP_I2C_PORT, AXP_ADDR, 0x90, (uint8_t)((v90 & 0xF8) | 0x02), 0, AXP_FREQ);
            vTaskDelay(pdMS_TO_TICKS(30));
            lines("mic on (LDOio0 3.3V)");
        }
    }

    {  // Built-in IMU: tilt control when no Mini JoyC answers
        auto who = lgfx::i2c::readRegister8(AXP_I2C_PORT, IMU_ADDR, 0x75, AXP_FREQ);
        uint8_t id = who.has_value() ? who.value() : 0;
        if (id == IMU_WHOAMI_MPU6886) {
            lgfx::i2c::writeRegister8(AXP_I2C_PORT, IMU_ADDR, 0x6B, 0x80, 0, AXP_FREQ);  // reset
            vTaskDelay(pdMS_TO_TICKS(10));
            static constexpr uint8_t init_cmd[][2] = {
                {0x6B, 0x01},  // PWR_MGMT_1: auto clock
                {0x1C, 0x08},  // ACCEL_CONFIG: +-4 g
                {0x1B, 0x10},  // GYRO_CONFIG: +-1000 dps
                {0x1A, 0x01},  // CONFIG: gyro DLPF
                {0x19, 0x03},  // SMPLRT_DIV
                {0x37, 0xC0},  // INT_PIN_CFG: active low, open drain
                {0x38, 0x00},  // INT_ENABLE: off
                {0x1D, 0x03},  // ACCEL_CONFIG2: accel DLPF ~45 Hz
                {0x6A, 0x00},  // USER_CTRL
                {0x23, 0x00},  // FIFO_EN: off
            };
            bool ok = true;
            for (const auto &c : init_cmd) {
                bool written = false;
                for (int tries = 0; tries < 16 && !written; ++tries) {
                    lgfx::i2c::writeRegister8(AXP_I2C_PORT, IMU_ADDR, c[0], c[1], 0, AXP_FREQ);
                    auto v = lgfx::i2c::readRegister8(AXP_I2C_PORT, IMU_ADDR, c[0], AXP_FREQ);
                    written = v.has_value() && v.value() == c[1];
                }
                ok = ok && written;
            }
            imu_ok_ = ok;
            ESP_LOGI(TAG, "MPU6886 %s", ok ? "ready (tilt control available)" : "init failed");
        } else {
            ESP_LOGI(TAG, "no MPU6886 at 0x%02X (WHO_AM_I=0x%02X): tilt control unavailable", IMU_ADDR, id);
        }
    }

    ledc_timer_config_t tcfg = {};
    tcfg.speed_mode = LEDC_LOW_SPEED_MODE;
    tcfg.duty_resolution = LEDC_TIMER_10_BIT;
    tcfg.timer_num = LEDC_TIMER_0;
    tcfg.freq_hz = 2000;
    tcfg.clk_cfg = LEDC_AUTO_CLK;
    if (ledc_timer_config(&tcfg) == ESP_OK) {
        ledc_channel_config_t ccfg = {};
        ccfg.gpio_num = BUZZER_GPIO;
        ccfg.speed_mode = LEDC_LOW_SPEED_MODE;
        ccfg.channel = LEDC_CHANNEL_0;
        ccfg.intr_type = LEDC_INTR_DISABLE;
        ccfg.timer_sel = LEDC_TIMER_0;
        ccfg.duty = 0;
        ccfg.hpoint = 0;
        buzzer_inited_ = (ledc_channel_config(&ccfg) == ESP_OK);
    }

    xTaskCreatePinnedToCore(joy_task, "minijoyc", 3072, nullptr, 4, nullptr, 0);
}

bool StickHW::debounce(Key &k, bool raw) {
    if (raw == k.last_raw) {
        if (k.same < 255) k.same++;
    } else {
        k.last_raw = raw;
        k.same = 0;
    }
    if (k.same >= 1) k.stable = raw;  // two consecutive identical samples
    return k.stable;
}

void StickHW::poll(StickInput &out, uint32_t dt_ms) {
    uint32_t t = now_ms();

    if (imu_ok_) {
        uint8_t b[14];
        if (lgfx::i2c::readRegister(AXP_I2C_PORT, IMU_ADDR, 0x3B, b, sizeof(b), AXP_FREQ).has_value()) {
            auto s16 = [&b](int i) { return (int16_t)((b[i] << 8) | b[i + 1]); };
            out.imu_ok = true;
            out.ax = s16(0) / IMU_ACCEL_LSB_PER_G;
            out.ay = s16(2) / IMU_ACCEL_LSB_PER_G;
            out.az = s16(4) / IMU_ACCEL_LSB_PER_G;
            out.gx = s16(8) / IMU_GYRO_LSB_PER_DPS;
            out.gy = s16(10) / IMU_GYRO_LSB_PER_DPS;
            out.gz = s16(12) / IMU_GYRO_LSB_PER_DPS;
        }
    }

    out.joy_connected = s_joy_ok.load();
    out.joy_fw = s_joy_fw.load();
    out.joy_bus = out.joy_connected ? 0 : s_joy_bus.load();
    out.raw_x = s_joy_x.load();
    out.raw_y = s_joy_y.load();
    out.btn_stick = out.joy_connected && s_joy_btn.load();
    out.x = out.joy_connected ? norm_axis(out.raw_x) : 0.0f;
    out.y = out.joy_connected ? norm_axis(out.raw_y) : 0.0f;

    out.btn_a = debounce(key_a_, gpio_get_level(BTN_A_GPIO) == 0);
    out.btn_b = debounce(key_b_, gpio_get_level(BTN_B_GPIO) == 0);

    out.pwr_click = false;
    if (axp_ok_ && t - last_pek_ms_ >= 40) {
        last_pek_ms_ = t;
        // REG46H bit1 = PEK short press, bit0 = long press. Write 1 to clear.
        auto irq = lgfx::i2c::readRegister8(AXP_I2C_PORT, AXP_ADDR, 0x46, AXP_FREQ);
        if (irq.has_value() && (irq.value() & 0x03)) {
            lgfx::i2c::writeRegister8(AXP_I2C_PORT, AXP_ADDR, 0x46, irq.value() & 0x03, 0, AXP_FREQ);
            out.pwr_click = (irq.value() & 0x02) != 0;
        }
    }

    if (axp_ok_ && (last_bat_ms_ == 0 || t - last_bat_ms_ >= 2000)) {
        last_bat_ms_ = t;
        uint8_t v[2] = {};
        if (lgfx::i2c::readRegister(AXP_I2C_PORT, AXP_ADDR, 0x78, v, 2, AXP_FREQ).has_value()) {
            uint16_t raw = (uint16_t)((v[0] << 4) | (v[1] & 0x0F));
            bat_mv_ = (uint16_t)((raw * 11) / 10);
        }
        auto pwr = lgfx::i2c::readRegister8(AXP_I2C_PORT, AXP_ADDR, 0x00, AXP_FREQ);
        if (pwr.has_value()) usb_power_ = (pwr.value() & 0xA0) != 0;  // ACIN or VBUS present
        auto chg = lgfx::i2c::readRegister8(AXP_I2C_PORT, AXP_ADDR, 0x01, AXP_FREQ);
        if (chg.has_value()) charging_ = (chg.value() & 0x40) != 0;
    }
    out.bat_mv = bat_mv_;
    out.usb_power = usb_power_;
    out.charging = charging_;

    update_buzzer(dt_ms);
    update_led(dt_ms);
}

// ---------------------------------------------------------------------------
// Buzzer
// ---------------------------------------------------------------------------
void StickHW::set_muted(bool muted) {
    muted_ = muted;
    if (muted_) {
        clear_notes();
        set_buzzer_freq(0);
    }
}

void StickHW::clear_notes() {
    note_head_ = note_tail_ = 0;
    note_rem_ms_ = 0;
}

void StickHW::queue_note(uint16_t freq, uint16_t ms) {
    int next = (note_tail_ + 1) % MAX_NOTES;
    if (next == note_head_) return;
    notes_[note_tail_] = {freq, ms};
    note_tail_ = next;
}

void StickHW::set_buzzer_freq(uint16_t freq) {
    if (!buzzer_inited_) return;
    if (freq == 0 || muted_) {
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 0);
    } else {
        ledc_set_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0, freq);
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 256);
    }
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

void StickHW::update_buzzer(uint32_t dt_ms) {
    if (!buzzer_inited_ || muted_) return;
    if (note_rem_ms_ > 0) {
        note_rem_ms_ -= (int)dt_ms;
        if (note_rem_ms_ > 0) return;
    }
    if (note_head_ != note_tail_) {
        ToneNote n = notes_[note_head_];
        note_head_ = (note_head_ + 1) % MAX_NOTES;
        note_rem_ms_ = n.ms;
        set_buzzer_freq(n.freq);
    } else {
        set_buzzer_freq(0);
    }
}

void StickHW::play_sfx(SoundEffect sfx) {
    if (muted_ || !buzzer_inited_) return;
    clear_notes();
    switch (sfx) {
        case SFX_EXPR:
            queue_note(784, 22);
            queue_note(1046, 30);
            break;
        case SFX_WINK:
            queue_note(1318, 18);
            break;
        case SFX_NOD:
            queue_note(660, 22);
            queue_note(990, 32);
            break;
        case SFX_SPIN:
            queue_note(330, 20);
            queue_note(523, 20);
            queue_note(784, 22);
            queue_note(1175, 36);
            break;
        case SFX_THEME:
            queue_note(523, 26);
            queue_note(659, 26);
            queue_note(784, 40);
            break;
        case SFX_MODE:
            queue_note(880, 30);
            queue_note(0, 20);
            queue_note(880, 30);
            break;
        case SFX_LINK:
            queue_note(523, 40);
            queue_note(784, 40);
            queue_note(1046, 70);
            break;
        case SFX_UNLINK:
            queue_note(659, 50);
            queue_note(392, 80);
            break;
        case SFX_BOOT:
            queue_note(240, 22);
            queue_note(360, 22);
            queue_note(540, 24);
            queue_note(820, 36);
            break;
        default:
            break;
    }
}

// ---------------------------------------------------------------------------
// Mini JoyC RGB LED
// ---------------------------------------------------------------------------
void StickHW::flash_led(uint8_t r, uint8_t g, uint8_t b, float duration_s) {
    led_r_ = r;
    led_g_ = g;
    led_b_ = b;
    led_duration_ = duration_s > 0.01f ? duration_s : 0.01f;
    led_timer_ = led_duration_;
}

void StickHW::set_ambient(uint8_t r, uint8_t g, uint8_t b) {
    amb_r_ = r;
    amb_g_ = g;
    amb_b_ = b;
}

void StickHW::update_led(uint32_t dt_ms) {
    uint8_t r = amb_r_, g = amb_g_, b = amb_b_;
    if (led_timer_ > 0.0f) {
        led_timer_ -= dt_ms / 1000.0f;
        if (led_timer_ < 0.0f) led_timer_ = 0.0f;
        float k = (led_timer_ / led_duration_) * 0.30f;  // SK6812 is very bright
        r = (uint8_t)std::max<float>(amb_r_, led_r_ * k);
        g = (uint8_t)std::max<float>(amb_g_, led_g_ * k);
        b = (uint8_t)std::max<float>(amb_b_, led_b_ * k);
    }
    s_led_rgb = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
}
