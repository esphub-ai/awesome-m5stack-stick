#pragma once

#include <cstdint>

// M5StickC Plus (ESP32-PICO-D4, AXP192) + M5Stack Mini JoyC HAT (STM32F030 @ I2C 0x54).
struct StickInput {
    bool joy_connected = false;
    uint8_t joy_fw = 0;
    uint8_t joy_bus = 0;  // while absent: bit0 = SDA (G0) held low, bit1 = SCL (G26) held low
    int16_t raw_x = 0;  // Mini JoyC calibrated position, -512..511, 0 = centre
    int16_t raw_y = 0;

    // Normalized [-1, +1] after deadzone. Portrait, HAT end up:
    // x > 0 = stick pushed right, y > 0 = stick pushed up (towards the HAT end).
    float x = 0.0f;
    float y = 0.0f;

    bool btn_stick = false;  // Mini JoyC stick click
    bool btn_a = false;      // Front M5 key (GPIO37)
    bool btn_b = false;      // Side key (GPIO39)
    bool pwr_click = false;  // AXP192 power key short-press event (one frame)

    // Built-in MPU6886 (StickC Plus 1.1). Screen frame: +X right, +Y towards the HAT end,
    // +Z out of the screen. Accelerometer reads +1 g on the axis pointing up.
    bool imu_ok = false;
    float ax = 0.0f, ay = 0.0f, az = 0.0f;  // g
    float gx = 0.0f, gy = 0.0f, gz = 0.0f;  // deg/s

    uint16_t bat_mv = 0;     // AXP192 battery voltage, 0 if unknown
    bool usb_power = false;
    bool charging = false;
};

enum SoundEffect {
    SFX_NONE = 0,
    SFX_EXPR,
    SFX_WINK,
    SFX_NOD,
    SFX_SPIN,
    SFX_THEME,
    SFX_MODE,
    SFX_LINK,
    SFX_UNLINK,
    SFX_BOOT,
};

class StickHW {
public:
    void init();
    void poll(StickInput &out, uint32_t dt_ms);

    void set_muted(bool muted);
    bool is_muted() const { return muted_; }
    void play_sfx(SoundEffect sfx);

    // Mini JoyC SK6812: short flash that fades back to the ambient colour.
    void flash_led(uint8_t r, uint8_t g, uint8_t b, float duration_s = 0.18f);
    void set_ambient(uint8_t r, uint8_t g, uint8_t b);

private:
    // Debounced GPIO keys (GPIO36/39 can glitch low while Wi-Fi calibrates)
    struct Key {
        bool stable = false;
        bool last_raw = false;
        uint8_t same = 0;
    };
    Key key_a_, key_b_;
    static bool debounce(Key &k, bool raw);

    uint32_t last_pek_ms_ = 0;
    uint32_t last_bat_ms_ = 0;
    uint16_t bat_mv_ = 0;
    bool usb_power_ = false;
    bool charging_ = false;
    bool axp_ok_ = false;
    bool imu_ok_ = false;

    // Buzzer sequencer (passive buzzer on GPIO2)
    bool muted_ = false;
    bool buzzer_inited_ = false;
    struct ToneNote {
        uint16_t freq;
        uint16_t ms;
    };
    static constexpr int MAX_NOTES = 12;
    ToneNote notes_[MAX_NOTES];
    int note_head_ = 0;
    int note_tail_ = 0;
    int note_rem_ms_ = 0;
    void queue_note(uint16_t freq, uint16_t ms);
    void clear_notes();
    void update_buzzer(uint32_t dt_ms);
    void set_buzzer_freq(uint16_t freq);

    // LED fade state
    float led_r_ = 0, led_g_ = 0, led_b_ = 0;
    float led_timer_ = 0, led_duration_ = 0.18f;
    uint8_t amb_r_ = 0, amb_g_ = 4, amb_b_ = 8;
    void update_led(uint32_t dt_ms);
};
