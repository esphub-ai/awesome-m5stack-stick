// Board-independent parts of StickHW: key debounce, tone sequencer, sound effects, LED fade.
#include "hw_stick.hpp"

#include <algorithm>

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

// ---------------------------------------------------------------------------
// Tone sequencer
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
    if (!tone_ok_) return;
    if (muted_) freq = 0;
    if (freq == tone_freq_) return;
    tone_freq_ = freq;
    board_set_tone(freq);
}

void StickHW::update_buzzer(uint32_t dt_ms) {
    if (!tone_ok_ || muted_) return;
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
    if (muted_ || !tone_ok_) return;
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
// LED (Mini JoyC SK6812)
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
    board_set_led(r, g, b);
}
