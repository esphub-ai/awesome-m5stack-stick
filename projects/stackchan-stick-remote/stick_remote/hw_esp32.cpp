// StickHW backend for the ESP32 sticks:
//   M5StickC Plus  (AXP192 PMIC: power key IRQ, battery ADC)
//   M5StickC Plus2 (no PMIC: GPIO4 power latch, power key on GPIO35, battery divider on GPIO38)
// Both: MPU6886 on the internal I2C bus (G21/G22), passive buzzer on G2, Mini JoyC HAT on G0/G26.
#include "hw_stick.hpp"

#include <M5GFX.h>
#include <atomic>
#include <cmath>
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "HW_STICK";

namespace {

// ---------------------------------------------------------------------------
// Pins
// ---------------------------------------------------------------------------
constexpr gpio_num_t BTN_A_GPIO  = GPIO_NUM_37;  // front M5 key, external pull-up
constexpr gpio_num_t BTN_B_GPIO  = GPIO_NUM_39;  // side key, external pull-up
constexpr gpio_num_t BUZZER_GPIO = GPIO_NUM_2;   // passive buzzer

// Internal bus: AXP192 (Plus only) and the MPU6886. M5GFX owns I2C_NUM_1 on the Plus (backlight).
constexpr int INT_I2C_PORT = 1;
constexpr int INT_SDA_GPIO = 21;
constexpr int INT_SCL_GPIO = 22;
constexpr uint32_t INT_FREQ = 400000;
constexpr uint8_t AXP_ADDR = 0x34;

// StickC Plus2
constexpr gpio_num_t PLUS2_HOLD_GPIO = GPIO_NUM_4;    // power latch, must stay high
constexpr gpio_num_t PLUS2_PWR_GPIO  = GPIO_NUM_35;   // power key, active low
constexpr adc_channel_t PLUS2_BAT_ADC = ADC_CHANNEL_2;  // GPIO38, battery / 2

// MPU6886 IMU (some StickC Plus units have none).
constexpr uint8_t IMU_ADDR = 0x68;
constexpr uint8_t IMU_WHOAMI_MPU6886 = 0x19;
constexpr float IMU_ACCEL_LSB_PER_G = 8192.0f;   // +-4 g
constexpr float IMU_GYRO_LSB_PER_DPS = 32.8f;    // +-1000 dps

// Mini JoyC HAT: SDA = G0, SCL = G26. Must not share I2C_NUM_1 with the internal bus.
constexpr int JOY_I2C_PORT = 0;
constexpr int JOY_SDA_GPIO = 0;
constexpr int JOY_SCL_GPIO = 26;
constexpr uint8_t JOY_ADDR = 0x54;
constexpr uint32_t JOY_FREQ = 100000;

constexpr uint8_t REG_POS_X  = 0x10;  // int16 LE, -512..511
constexpr uint8_t REG_POS_Y  = 0x12;
constexpr uint8_t REG_BUTTON = 0x30;  // raw pin, 0 = pressed
constexpr uint8_t REG_LED    = 0x40;  // R, G, B (only a 4-byte write is accepted)
constexpr uint8_t REG_FW_VER = 0xFE;

uint32_t now_ms() {
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

// Board state (one StickHW instance)
lgfx::boards::board_t s_board = lgfx::boards::board_unknown;
bool s_plus2 = false;
bool s_axp_ok = false;
bool s_imu_ok = false;
uint32_t s_last_pek_ms = 0;
uint32_t s_last_bat_ms = 0;
uint32_t s_pwr_down_ms = 0;
bool s_pwr_was_down = false;
uint16_t s_bat_mv = 0;
bool s_usb_power = false;
bool s_charging = false;
adc_oneshot_unit_handle_t s_adc = nullptr;
adc_cali_handle_t s_adc_cali = nullptr;

// ---------------------------------------------------------------------------
// Mini JoyC poller (own task on core 0)
//
// The STM32 firmware answers one register per write and debounces the stick
// click inside its I2C handler (a busy loop), so a register write that comes
// right after the button read can be NACKed. Read X, Y and the button in turn
// with short gaps, and tolerate isolated NACKs.
// ---------------------------------------------------------------------------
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
    uint32_t absent_polls = 0;

    while (true) {
        if (!s_joy_ok.load()) {
            uint8_t ver = 0;
            if (joy_read(REG_FW_VER, &ver, 1)) {
                s_joy_fw = ver;
                s_joy_ok = true;
                fails = 0;
                led_written = 0xFFFFFFFFu;
                absent_polls = 0;
                s_joy_bus = 0;
                ESP_LOGI(TAG, "Mini JoyC detected at 0x%02X (FW v%u)", JOY_ADDR, ver);
            } else {
                // Idle bus levels tell "nothing attached" (both high) from a HAT that holds a line low.
                uint8_t bus = (gpio_get_level((gpio_num_t)JOY_SDA_GPIO) ? 0 : 1) |
                              (gpio_get_level((gpio_num_t)JOY_SCL_GPIO) ? 0 : 2);
                s_joy_bus = bus;
                if (absent_polls++ % 120 == 0) {  // once a minute
                    ESP_LOGI(TAG, "no Mini JoyC at 0x%02X (SDA G%d %s, SCL G%d %s)", JOY_ADDR, JOY_SDA_GPIO,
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

bool imu_init() {
    auto who = lgfx::i2c::readRegister8(INT_I2C_PORT, IMU_ADDR, 0x75, INT_FREQ);
    uint8_t id = who.has_value() ? who.value() : 0;
    if (id != IMU_WHOAMI_MPU6886) {
        ESP_LOGI(TAG, "no MPU6886 at 0x%02X (WHO_AM_I=0x%02X): tilt control unavailable", IMU_ADDR, id);
        return false;
    }
    lgfx::i2c::writeRegister8(INT_I2C_PORT, IMU_ADDR, 0x6B, 0x80, 0, INT_FREQ);  // reset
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
            lgfx::i2c::writeRegister8(INT_I2C_PORT, IMU_ADDR, c[0], c[1], 0, INT_FREQ);
            auto v = lgfx::i2c::readRegister8(INT_I2C_PORT, IMU_ADDR, c[0], INT_FREQ);
            written = v.has_value() && v.value() == c[1];
        }
        ok = ok && written;
    }
    ESP_LOGI(TAG, "MPU6886 %s", ok ? "ready (tilt control available)" : "init failed");
    return ok;
}

void plus2_battery_init() {
    adc_oneshot_unit_init_cfg_t unit_cfg = {};
    unit_cfg.unit_id = ADC_UNIT_1;
    if (adc_oneshot_new_unit(&unit_cfg, &s_adc) != ESP_OK) {
        s_adc = nullptr;
        ESP_LOGW(TAG, "battery ADC unavailable");
        return;
    }
    adc_oneshot_chan_cfg_t chan_cfg = {};
    chan_cfg.atten = ADC_ATTEN_DB_12;
    chan_cfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    adc_oneshot_config_channel(s_adc, PLUS2_BAT_ADC, &chan_cfg);
#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    adc_cali_line_fitting_config_t cali_cfg = {};
    cali_cfg.unit_id = ADC_UNIT_1;
    cali_cfg.atten = ADC_ATTEN_DB_12;
    cali_cfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    if (adc_cali_create_scheme_line_fitting(&cali_cfg, &s_adc_cali) != ESP_OK) s_adc_cali = nullptr;
#endif
}

uint16_t plus2_battery_mv() {
    if (!s_adc) return 0;
    int sum = 0, n = 0;
    for (int i = 0; i < 8; ++i) {
        int raw = 0;
        if (adc_oneshot_read(s_adc, PLUS2_BAT_ADC, &raw) != ESP_OK) continue;
        int mv = 0;
        if (s_adc_cali == nullptr || adc_cali_raw_to_voltage(s_adc_cali, raw, &mv) != ESP_OK) {
            mv = raw * 3300 / 4095;  // uncalibrated fallback
        }
        sum += mv;
        n++;
    }
    return n ? (uint16_t)(2 * sum / n) : 0;  // 1:1 divider
}

}  // namespace

// ---------------------------------------------------------------------------
// StickHW (ESP32 sticks)
// ---------------------------------------------------------------------------
const char *StickHW::board_name() {
    return s_plus2 ? "M5StickC Plus2" : "M5StickC Plus";
}

bool StickHW::has_power_key() {
    return true;
}

bool StickHW::has_joyc_port() {
    return true;
}

void StickHW::init_display(M5GFX &display) {
    display.init();
    s_board = display.getBoard();
    s_plus2 = (s_board == lgfx::boards::board_M5StickCPlus2);
}

void StickHW::init() {
    gpio_config_t btn_cfg = {};
    btn_cfg.pin_bit_mask = (1ULL << BTN_A_GPIO) | (1ULL << BTN_B_GPIO);
    if (s_plus2) btn_cfg.pin_bit_mask |= (1ULL << PLUS2_PWR_GPIO);
    btn_cfg.mode = GPIO_MODE_INPUT;
    btn_cfg.pull_up_en = GPIO_PULLUP_DISABLE;  // input-only pins, pulled up on the board
    btn_cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    btn_cfg.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&btn_cfg);

    if (s_plus2) {
        // Power latch: already driven high at boot (main.cpp) and by M5GFX; keep it that way.
        gpio_set_level(PLUS2_HOLD_GPIO, 1);
        gpio_set_direction(PLUS2_HOLD_GPIO, GPIO_MODE_OUTPUT);
        // M5GFX does not touch the internal bus on the Plus2.
        if (!lgfx::i2c::init(INT_I2C_PORT, INT_SDA_GPIO, INT_SCL_GPIO).has_value()) {
            ESP_LOGW(TAG, "internal I2C init failed");
        }
        plus2_battery_init();
        ESP_LOGI(TAG, "M5StickC Plus2: GPIO power latch, battery on GPIO38");
    } else {
        // AXP192 is already initialised on I2C_NUM_1 by M5GFX (backlight).
        auto status = lgfx::i2c::readRegister8(INT_I2C_PORT, AXP_ADDR, 0x00, INT_FREQ);
        s_axp_ok = status.has_value();
        if (s_axp_ok) {
            ESP_LOGI(TAG, "M5StickC Plus: AXP192 ready (REG00=0x%02X)", status.value());
        } else {
            ESP_LOGW(TAG, "AXP192 not responding (board=%d)", (int)s_board);
        }
    }

    s_imu_ok = imu_init();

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
        tone_ok_ = (ledc_channel_config(&ccfg) == ESP_OK);
    }

    xTaskCreatePinnedToCore(joy_task, "minijoyc", 3072, nullptr, 4, nullptr, 0);
}

void StickHW::poll(StickInput &out, uint32_t dt_ms) {
    uint32_t t = now_ms();

    if (s_imu_ok) {
        uint8_t b[14];
        if (lgfx::i2c::readRegister(INT_I2C_PORT, IMU_ADDR, 0x3B, b, sizeof(b), INT_FREQ).has_value()) {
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
    if (s_plus2) {
        // Short press (released within 1 s) of the power key; a long hold is left to the hardware.
        bool down = debounce(key_pwr_, gpio_get_level(PLUS2_PWR_GPIO) == 0);
        if (down && !s_pwr_was_down) s_pwr_down_ms = t;
        if (!down && s_pwr_was_down && t - s_pwr_down_ms < 1000) out.pwr_click = true;
        s_pwr_was_down = down;
    } else if (s_axp_ok && t - s_last_pek_ms >= 40) {
        s_last_pek_ms = t;
        // REG46H bit1 = PEK short press, bit0 = long press. Write 1 to clear.
        auto irq = lgfx::i2c::readRegister8(INT_I2C_PORT, AXP_ADDR, 0x46, INT_FREQ);
        if (irq.has_value() && (irq.value() & 0x03)) {
            lgfx::i2c::writeRegister8(INT_I2C_PORT, AXP_ADDR, 0x46, irq.value() & 0x03, 0, INT_FREQ);
            out.pwr_click = (irq.value() & 0x02) != 0;
        }
    }

    if (s_last_bat_ms == 0 || t - s_last_bat_ms >= 2000) {
        s_last_bat_ms = t;
        if (s_plus2) {
            s_bat_mv = plus2_battery_mv();
        } else if (s_axp_ok) {
            uint8_t v[2] = {};
            if (lgfx::i2c::readRegister(INT_I2C_PORT, AXP_ADDR, 0x78, v, 2, INT_FREQ).has_value()) {
                uint16_t raw = (uint16_t)((v[0] << 4) | (v[1] & 0x0F));
                s_bat_mv = (uint16_t)((raw * 11) / 10);
            }
            auto pwr = lgfx::i2c::readRegister8(INT_I2C_PORT, AXP_ADDR, 0x00, INT_FREQ);
            if (pwr.has_value()) s_usb_power = (pwr.value() & 0xA0) != 0;  // ACIN or VBUS present
            auto chg = lgfx::i2c::readRegister8(INT_I2C_PORT, AXP_ADDR, 0x01, INT_FREQ);
            if (chg.has_value()) s_charging = (chg.value() & 0x40) != 0;
        }
    }
    out.bat_mv = s_bat_mv;
    out.usb_power = s_usb_power;
    out.charging = s_charging;

    update_buzzer(dt_ms);
    update_led(dt_ms);
}

void StickHW::board_set_tone(uint16_t freq) {
    if (freq == 0) {
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 0);
    } else {
        ledc_set_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0, freq);
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 256);
    }
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

void StickHW::board_set_led(uint8_t r, uint8_t g, uint8_t b) {
    s_led_rgb = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
}
