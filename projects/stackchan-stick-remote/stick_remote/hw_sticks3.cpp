// StickHW backend for the M5StickS3 (ESP32-S3), through M5Unified:
//   KEY1 (G11) = A, KEY2 (G12) = B, BMI270 IMU (M5Unified maps it to the StickC Plus axis frame),
//   ES8311 + AW8737 speaker, M5PM1 PMIC battery readings.
// The power key belongs to the M5PM1 (a click resets the stick), so it is not an input here.
// The Mini JoyC HAT is not StickS3-compatible (M5Stack docs), so there is no joystick poller.
#include "hw_stick.hpp"

#include <M5Unified.h>
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "HW_STICK";

namespace {

constexpr uint8_t SPEAKER_VOLUME = 96;  // 0..255; the speaker is much louder than the StickC buzzer

uint32_t s_last_bat_ms = 0;
uint16_t s_bat_mv = 0;
bool s_usb_power = false;
bool s_charging = false;

uint32_t now_ms() {
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

}  // namespace

const char *StickHW::board_name() {
    return "M5StickS3";
}

bool StickHW::has_power_key() {
    return false;
}

bool StickHW::has_joyc_port() {
    return false;
}

void StickHW::init_display(M5GFX &display) {
    (void)display;  // M5.Display, initialised by M5.begin()
    auto cfg = M5.config();
    cfg.internal_imu = true;
    cfg.internal_spk = true;
    cfg.internal_mic = false;
    cfg.internal_rtc = false;
    M5.begin(cfg);
}

void StickHW::init() {
    ESP_LOGI(TAG, "M5StickS3: board=%d imu=%d speaker=%d", (int)M5.getBoard(), (int)M5.Imu.getType(),
             M5.Speaker.isEnabled() ? 1 : 0);
    if (M5.Imu.isEnabled()) {
        ESP_LOGI(TAG, "BMI270 ready (tilt control available)");
    } else {
        ESP_LOGW(TAG, "no IMU: tilt control unavailable");
    }
    if (M5.Speaker.isEnabled()) {
        M5.Speaker.setVolume(SPEAKER_VOLUME);
        tone_ok_ = M5.Speaker.begin();
    }
}

void StickHW::poll(StickInput &out, uint32_t dt_ms) {
    uint32_t t = now_ms();
    M5.update();

    if (M5.Imu.isEnabled()) {
        M5.Imu.update();  // no new sample this frame: getImuData() repeats the last one
        const auto &d = M5.Imu.getImuData();
        out.imu_ok = true;
        out.ax = d.accel.x;
        out.ay = d.accel.y;
        out.az = d.accel.z;
        out.gx = d.gyro.x;
        out.gy = d.gyro.y;
        out.gz = d.gyro.z;
    }

    out.btn_a = debounce(key_a_, M5.BtnA.isPressed());
    out.btn_b = debounce(key_b_, M5.BtnB.isPressed());
    out.pwr_click = false;

    if (s_last_bat_ms == 0 || t - s_last_bat_ms >= 2000) {
        s_last_bat_ms = t;
        int16_t mv = M5.Power.getBatteryVoltage();
        s_bat_mv = mv > 0 ? (uint16_t)mv : 0;
        s_usb_power = M5.Power.getVBUSVoltage() > 4000;
        s_charging = M5.Power.isCharging();
    }
    out.bat_mv = s_bat_mv;
    out.usb_power = s_usb_power;
    out.charging = s_charging;

    update_buzzer(dt_ms);
    update_led(dt_ms);
}

void StickHW::board_set_tone(uint16_t freq) {
    if (freq == 0) {
        M5.Speaker.stop(0);
    } else {
        M5.Speaker.tone(freq, UINT32_MAX, 0, true);
    }
}

void StickHW::board_set_led(uint8_t, uint8_t, uint8_t) {}
