#pragma once

#include <cstdint>

#include "sdkconfig.h"

// The StickS3 (ESP32-S3: BMI270, ES8311 speaker, M5PM1) is brought up through M5Unified.
// The StickC Plus / Plus2 (ESP32) keep the lean M5GFX-only path.
#if defined(CONFIG_IDF_TARGET_ESP32S3)
#define STICK_USE_M5UNIFIED 1
#else
#define STICK_USE_M5UNIFIED 0
#endif

#include <M5GFX.h>

// M5StickC Plus / Plus2 (+ optional M5Stack Mini JoyC HAT, STM32F030 @ I2C 0x54) and M5StickS3.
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
    bool btn_a = false;      // Front key (StickC: GPIO37, StickS3: KEY1)
    bool btn_b = false;      // Side key (StickC: GPIO39, StickS3: KEY2)
    bool pwr_click = false;  // Power key short-press event (one frame); never set on the StickS3

    // Built-in IMU (MPU6886, or BMI270 on the StickS3). Screen frame: +X right, +Y towards the
    // HAT end, +Z out of the screen. Accelerometer reads +1 g on the axis pointing up.
    bool imu_ok = false;
    float ax = 0.0f, ay = 0.0f, az = 0.0f;  // g
    float gx = 0.0f, gy = 0.0f, gz = 0.0f;  // deg/s

    uint16_t bat_mv = 0;     // battery voltage, 0 if unknown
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
    // Brings up the panel (on the StickS3 this is the whole M5Unified board init; the
    // display passed in must then be M5.Display).
    void init_display(M5GFX &display);
    void init();
    void poll(StickInput &out, uint32_t dt_ms);

    static const char *board_name();
    static bool has_power_key();  // Power key short-press usable as an input
    static bool has_joyc_port();  // Mini JoyC HAT supported on this board

    void set_muted(bool muted);
    bool is_muted() const { return muted_; }
    void play_sfx(SoundEffect sfx);

    // Mini JoyC SK6812: short flash that fades back to the ambient colour.
    void flash_led(uint8_t r, uint8_t g, uint8_t b, float duration_s = 0.18f);
    void set_ambient(uint8_t r, uint8_t g, uint8_t b);

private:
    // Debounced keys (GPIO36/39 can glitch low while Wi-Fi calibrates)
    struct Key {
        bool stable = false;
        bool last_raw = false;
        uint8_t same = 0;
    };
    Key key_a_, key_b_, key_pwr_;
    static bool debounce(Key &k, bool raw);

    // Board backend (hw_esp32.cpp / hw_sticks3.cpp)
    bool tone_ok_ = false;
    void board_set_tone(uint16_t freq);  // 0 = silent
    void board_set_led(uint8_t r, uint8_t g, uint8_t b);

    // Tone sequencer (buzzer on the StickC, speaker on the StickS3)
    bool muted_ = false;
    uint16_t tone_freq_ = 0xFFFF;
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
