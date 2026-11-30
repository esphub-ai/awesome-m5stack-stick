#include "sfx.h"

#include <math.h>
#include <string.h>
#include "board.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "sfx";

#define PIN_ES8311_MCLK 18
#define PIN_ES8311_BCLK 17
#define PIN_ES8311_LRCK 15
#define PIN_ES8311_DIN  14

#define SFX_RATE        16000
#define SFX_TWO_PI      6.28318530717958647692f

typedef struct {
    sfx_kind_t kind;
    uint8_t pitch_step;
} sfx_msg_t;

static QueueHandle_t s_queue;
static i2s_chan_handle_t s_tx;
static esp_codec_dev_handle_t s_codec;
static bool s_ready;
static uint32_t s_rng = 0x12345678;

static inline float rand_signed(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return ((float)(int32_t)s_rng) * (1.0f / 2147483648.0f);
}

static void write_samples(const int16_t *pcm, int count)
{
    if (!s_codec || count <= 0) return;
    esp_codec_dev_write(s_codec, (void *)pcm, count * (int)sizeof(int16_t));
}

static void play_chop(uint8_t pitch_step)
{
    /* Crisp wood-board "thock" + crunchy cucumber snap (~42 ms). */
    const int n = (SFX_RATE * 42) / 1000;
    int16_t buf[n];
    float pitch_mul = 1.0f + (float)(pitch_step > 12 ? 12 : pitch_step) * 0.045f;
    float phase = 0.0f;
    float lp = 0.0f;
    for (int i = 0; i < n; ++i) {
        float t = (float)i / (float)n;
        float env_wood = expf(-t * 8.5f);
        float env_crunch = (t < 0.45f) ? expf(-t * 14.0f) : 0.0f;
        float freq = (240.0f - 130.0f * t) * pitch_mul;
        phase += SFX_TWO_PI * freq / (float)SFX_RATE;
        float noise = rand_signed();
        lp = lp * 0.45f + noise * 0.55f;
        float sample = 0.65f * sinf(phase) * env_wood + 0.55f * (noise - lp) * env_crunch;
        float s = sample * 22000.0f;
        if (s > 32000.0f) s = 32000.0f;
        if (s < -32000.0f) s = -32000.0f;
        buf[i] = (int16_t)s;
    }
    write_samples(buf, n);
}

static void play_tone_seq(const float *freqs, const int *ms_list, int count, float amp)
{
    int16_t chunk[320];
    for (int k = 0; k < count; ++k) {
        int total = (SFX_RATE * ms_list[k]) / 1000;
        float phase = 0.0f;
        int done = 0;
        while (done < total) {
            int cur = total - done;
            if (cur > 320) cur = 320;
            for (int i = 0; i < cur; ++i) {
                float u = (float)(done + i) / (float)total;
                float env = sinf(3.14159265f * u) * expf(-u * 1.6f);
                phase += SFX_TWO_PI * freqs[k] / (float)SFX_RATE;
                float val = (0.75f * sinf(phase) + 0.25f * sinf(phase * 2.0f)) * env * amp;
                chunk[i] = (int16_t)val;
            }
            write_samples(chunk, cur);
            done += cur;
        }
    }
}

static void play_clang(void)
{
    const int n = (SFX_RATE * 140) / 1000;
    int16_t chunk[320];
    float p1 = 0.0f, p2 = 0.0f;
    int done = 0;
    while (done < n) {
        int cur = n - done;
        if (cur > 320) cur = 320;
        for (int i = 0; i < cur; ++i) {
            float u = (float)(done + i) / (float)n;
            float env = expf(-u * 6.0f);
            p1 += SFX_TWO_PI * 195.0f / (float)SFX_RATE;
            p2 += SFX_TWO_PI * 283.0f / (float)SFX_RATE;
            float s = (0.5f * sinf(p1) + 0.5f * sinf(p2) + 0.25f * rand_signed()) * env * 20000.0f;
            chunk[i] = (int16_t)s;
        }
        write_samples(chunk, cur);
        done += cur;
    }
}

static void sfx_task(void *arg)
{
    (void)arg;
    sfx_msg_t msg;
    int16_t silence[160] = {0};

    for (;;) {
        if (xQueueReceive(s_queue, &msg, portMAX_DELAY) == pdTRUE) {
            /* Drain stale chop spam if queue backed up during ultra-fast cranking. */
            sfx_msg_t newer;
            while (uxQueueMessagesWaiting(s_queue) > 1 && xQueueReceive(s_queue, &newer, 0) == pdTRUE) {
                if (newer.kind != SFX_CHOP || msg.kind == SFX_CHOP) {
                    msg = newer;
                }
            }
            switch (msg.kind) {
            case SFX_CHOP:
                play_chop(msg.pitch_step);
                break;
            case SFX_GOLD: {
                const float f[] = {1046.5f, 1318.5f, 1568.0f};
                const int d[] = {45, 45, 75};
                play_tone_seq(f, d, 3, 18000.0f);
                break;
            }
            case SFX_FEVER: {
                const float f[] = {523.25f, 659.25f, 783.99f, 1046.5f};
                const int d[] = {50, 50, 50, 100};
                play_tone_seq(f, d, 4, 18000.0f);
                break;
            }
            case SFX_CLANG:
                play_clang();
                break;
            case SFX_FINISH: {
                const float f[] = {783.99f, 659.25f, 783.99f, 1046.5f};
                const int d[] = {70, 70, 70, 180};
                play_tone_seq(f, d, 4, 19000.0f);
                break;
            }
            }
            write_samples(silence, 160);
        }
    }
}

esp_err_t sfx_init(void)
{
    ESP_RETURN_ON_ERROR(board_speaker_set_enabled(true), TAG, "speaker amp");

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &s_tx, NULL), TAG, "i2s chan");

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SFX_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = PIN_ES8311_MCLK,
            .bclk = PIN_ES8311_BCLK,
            .ws = PIN_ES8311_LRCK,
            .dout = PIN_ES8311_DIN,
            .din = I2S_GPIO_UNUSED,
        },
    };
    std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_tx, &std_cfg), TAG, "i2s std");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_tx), TAG, "i2s enable");

    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = I2C_NUM_1,
        .addr = ES8311_CODEC_DEFAULT_ADDR,
        .bus_handle = board_i2c_bus(),
    };
    const audio_codec_ctrl_if_t *ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    audio_codec_i2s_cfg_t data_cfg = {.port = I2S_NUM_1, .tx_handle = s_tx};
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&data_cfg);
    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();
    ESP_RETURN_ON_FALSE(ctrl_if && data_if && gpio_if, ESP_ERR_NO_MEM, TAG, "codec if");

    es8311_codec_cfg_t es_cfg = {
        .ctrl_if = ctrl_if,
        .gpio_if = gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = -1,
        .master_mode = false,
        .use_mclk = true,
        .hw_gain = {.pa_voltage = 5.0f, .codec_dac_voltage = 3.3f},
    };
    const audio_codec_if_t *codec_if = es8311_codec_new(&es_cfg);
    ESP_RETURN_ON_FALSE(codec_if, ESP_ERR_NO_MEM, TAG, "es8311");

    esp_codec_dev_cfg_t dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = codec_if,
        .data_if = data_if,
    };
    s_codec = esp_codec_dev_new(&dev_cfg);
    ESP_RETURN_ON_FALSE(s_codec, ESP_ERR_NO_MEM, TAG, "codec dev");

    esp_codec_dev_sample_info_t sample_cfg = {
        .bits_per_sample = I2S_DATA_BIT_WIDTH_16BIT,
        .channel = 1,
        .channel_mask = I2S_STD_SLOT_LEFT,
        .sample_rate = SFX_RATE,
    };
    ESP_RETURN_ON_FALSE(esp_codec_dev_open(s_codec, &sample_cfg) == ESP_CODEC_DEV_OK, ESP_FAIL, TAG, "codec open");
    esp_codec_dev_set_out_vol(s_codec, 74);
    esp_codec_dev_set_out_mute(s_codec, false);

    s_queue = xQueueCreate(6, sizeof(sfx_msg_t));
    ESP_RETURN_ON_FALSE(s_queue != NULL, ESP_ERR_NO_MEM, TAG, "sfx queue");
    xTaskCreatePinnedToCore(sfx_task, "sfx", 4096, NULL, 5, NULL, 1);
    s_ready = true;
    ESP_LOGI(TAG, "ES8311 SFX ready");
    return ESP_OK;
}

void sfx_play(sfx_kind_t kind, uint8_t pitch_step)
{
    if (!s_ready || !s_queue) return;
    sfx_msg_t msg = {.kind = kind, .pitch_step = pitch_step};
    xQueueSend(s_queue, &msg, 0);
}
