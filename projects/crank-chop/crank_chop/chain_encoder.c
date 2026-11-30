#include "chain_encoder.h"

#include <stdatomic.h>
#include <string.h>
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "chain_enc";

#define CHAIN_UART_NUM      UART_NUM_1
#define CHAIN_BAUD_RATE     115200
#define GROVE_PIN_A         9   /* StickS3 Grove Yellow */
#define GROVE_PIN_B         10  /* StickS3 Grove White */

#define PACK_HEAD_H         0xAA
#define PACK_HEAD_L         0x55
#define PACK_END_H          0x55
#define PACK_END_L          0xAA
#define PACK_MIN_LEN        9

#define CMD_ENC_GET_VALUE   0x10
#define CMD_ENC_GET_INC     0x11
#define CMD_ENC_RESET_VAL   0x13
#define CMD_SET_RGB_VALUE   0x20
#define CMD_SET_RGB_LIGHT   0x22
#define CMD_BTN_ACTIVE      0xE0
#define CMD_BTN_GET_STATUS  0xE1
#define CMD_GET_DEV_TYPE    0xFB
#define CMD_HEARTBEAT       0xFD
#define CMD_ENUM            0xFE

#define DEV_TYPE_ENCODER    0x0001

static atomic_bool s_connected = false;
static atomic_int s_delta_accum = 0;
static atomic_bool s_click_pending = false;
static atomic_uint_fast32_t s_target_rgb = 0x00208020; /* packed 0x00RRGGBB */
static atomic_bool s_rgb_dirty = true;

static uint8_t s_enc_id = 1;
static int s_tx_pin = GROVE_PIN_A;
static int s_rx_pin = GROVE_PIN_B;

static uint8_t s_rx_buf[256];
static int s_rx_len = 0;

static uint8_t calc_crc(const uint8_t *pkt, int total_len)
{
    uint8_t sum = 0;
    for (int i = 4; i < total_len - 3; ++i) {
        sum = (uint8_t)(sum + pkt[i]);
    }
    return sum;
}

static bool check_packet(const uint8_t *pkt, int len)
{
    if (len < PACK_MIN_LEN) return false;
    if (pkt[0] != PACK_HEAD_H || pkt[1] != PACK_HEAD_L) return false;
    if (pkt[len - 2] != PACK_END_H || pkt[len - 1] != PACK_END_L) return false;
    uint16_t payload_len = (uint16_t)pkt[2] | ((uint16_t)pkt[3] << 8);
    if ((int)payload_len + 6 != len) return false;
    return calc_crc(pkt, len) == pkt[len - 3];
}

static void send_packet(uint8_t id, uint8_t cmd, const uint8_t *data, uint16_t data_len)
{
    uint8_t tx[64];
    if (data_len + 9 > (int)sizeof(tx)) return;
    uint16_t cmd_size = (uint16_t)(3 + data_len);
    int total = (int)data_len + 9;
    tx[0] = PACK_HEAD_H;
    tx[1] = PACK_HEAD_L;
    tx[2] = (uint8_t)(cmd_size & 0xFF);
    tx[3] = (uint8_t)((cmd_size >> 8) & 0xFF);
    tx[4] = id;
    tx[5] = cmd;
    if (data_len > 0 && data) {
        memcpy(tx + 6, data, data_len);
    }
    tx[total - 3] = calc_crc(tx, total);
    tx[total - 2] = PACK_END_H;
    tx[total - 1] = PACK_END_L;
    uart_write_bytes(CHAIN_UART_NUM, (const char *)tx, total);
}

/* Reads UART until matching (id, cmd) packet arrives or timeout_ms expires.
 * Also captures asynchronous button press packets (0xE0) along the way. */
static bool wait_packet(uint8_t expect_id, uint8_t expect_cmd, uint8_t *out_pkt, int *out_len, int timeout_ms)
{
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000LL;
    while (esp_timer_get_time() < deadline) {
        int space = (int)sizeof(s_rx_buf) - s_rx_len;
        if (space <= 0) {
            s_rx_len = 0;
            space = (int)sizeof(s_rx_buf);
        }
        int n = uart_read_bytes(CHAIN_UART_NUM, s_rx_buf + s_rx_len, space, pdMS_TO_TICKS(5));
        if (n > 0) {
            s_rx_len += n;
        }

        int pos = 0;
        bool found = false;
        while (s_rx_len - pos >= PACK_MIN_LEN) {
            if (s_rx_buf[pos] != PACK_HEAD_H || s_rx_buf[pos + 1] != PACK_HEAD_L) {
                pos++;
                continue;
            }
            uint16_t plen = (uint16_t)s_rx_buf[pos + 2] | ((uint16_t)s_rx_buf[pos + 3] << 8);
            int total = (int)plen + 6;
            if (total < PACK_MIN_LEN || total > 64) {
                pos++;
                continue;
            }
            if (s_rx_len - pos < total) {
                break; /* wait for rest of frame */
            }
            const uint8_t *pkt = s_rx_buf + pos;
            if (!check_packet(pkt, total)) {
                pos++;
                continue;
            }
            uint8_t pid = pkt[4];
            uint8_t pcmd = pkt[5];
            if (pcmd == CMD_BTN_ACTIVE && pid == s_enc_id) {
                atomic_store(&s_click_pending, true);
            } else if (pid == expect_id && pcmd == expect_cmd) {
                if (out_pkt && out_len) {
                    memcpy(out_pkt, pkt, total);
                    *out_len = total;
                }
                found = true;
            }
            pos += total;
            if (found) break;
        }
        if (pos > 0) {
            int rem = s_rx_len - pos;
            if (rem > 0) memmove(s_rx_buf, s_rx_buf + pos, rem);
            s_rx_len = rem;
        }
        if (found) return true;
    }
    return false;
}

static bool configure_uart_pins(int tx_pin, int rx_pin)
{
    uart_flush_input(CHAIN_UART_NUM);
    s_rx_len = 0;
    if (uart_set_pin(CHAIN_UART_NUM, tx_pin, rx_pin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(15));
    uart_flush_input(CHAIN_UART_NUM);
    s_rx_len = 0;
    return true;
}

static bool probe_polarity(int tx_pin, int rx_pin)
{
    if (!configure_uart_pins(tx_pin, rx_pin)) return false;

    uint8_t resp[64];
    int rlen = 0;
    bool alive = false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        send_packet(0xFF, CMD_HEARTBEAT, NULL, 0);
        if (wait_packet(0xFF, CMD_HEARTBEAT, resp, &rlen, 60)) {
            alive = true;
            break;
        }
    }
    if (!alive) return false;

    /* Enumerate chain devices to assign IDs (1..N) and locate Chain Encoder. */
    uint8_t zero = 0x00;
    uint8_t count = 1;
    send_packet(0xFF, CMD_ENUM, &zero, 1);
    if (wait_packet(0xFF, CMD_ENUM, resp, &rlen, 100) && rlen >= 10) {
        count = resp[6];
        if (count == 0) count = 1;
    }

    uint8_t found_id = 1;
    for (uint8_t id = 1; id <= count; ++id) {
        send_packet(id, CMD_GET_DEV_TYPE, NULL, 0);
        if (wait_packet(id, CMD_GET_DEV_TYPE, resp, &rlen, 60) && rlen >= 11) {
            uint16_t dev_type = (uint16_t)resp[6] | ((uint16_t)resp[7] << 8);
            ESP_LOGI(TAG, "Chain device id=%u type=0x%04x", id, dev_type);
            if (dev_type == DEV_TYPE_ENCODER) {
                found_id = id;
                break;
            }
        }
    }

    s_tx_pin = tx_pin;
    s_rx_pin = rx_pin;
    s_enc_id = found_id;

    /* Set RGB brightness to 70% (do not wear flash). */
    uint8_t light_args[2] = {70, 0x00};
    send_packet(s_enc_id, CMD_SET_RGB_LIGHT, light_args, sizeof(light_args));
    wait_packet(s_enc_id, CMD_SET_RGB_LIGHT, resp, &rlen, 60);

    /* Reset encoder counter to 0 cleanly. */
    send_packet(s_enc_id, CMD_ENC_RESET_VAL, NULL, 0);
    wait_packet(s_enc_id, CMD_ENC_RESET_VAL, resp, &rlen, 60);

    ESP_LOGI(TAG, "Chain Encoder connected! TX=GPIO%d RX=GPIO%d devices=%u enc_id=%u",
             s_tx_pin, s_rx_pin, count, s_enc_id);
    return true;
}

static void chain_poll_task(void *arg)
{
    (void)arg;
    /* Allow Chain Encoder STM32G031 to finish booting after Grove 5V enable. */
    vTaskDelay(pdMS_TO_TICKS(280));

    int16_t last_val = 0;
    bool have_last = false;
    bool last_btn_down = false;
    int fail_streak = 0;
    int poll_cycle = 0;
    uint8_t resp[64];
    int rlen = 0;

    for (;;) {
        if (!atomic_load(&s_connected)) {
            if (probe_polarity(GROVE_PIN_A, GROVE_PIN_B) ||
                probe_polarity(GROVE_PIN_B, GROVE_PIN_A)) {
                atomic_store(&s_connected, true);
                atomic_store(&s_rgb_dirty, true);
                have_last = false;
                last_btn_down = false;
                fail_streak = 0;
            } else {
                vTaskDelay(pdMS_TO_TICKS(1000));
                continue;
            }
        }

        /* 1) Read cumulative encoder value (robust against occasional drops). */
        send_packet(s_enc_id, CMD_ENC_GET_VALUE, NULL, 0);
        if (wait_packet(s_enc_id, CMD_ENC_GET_VALUE, resp, &rlen, 30) && rlen >= 11) {
            int16_t val = (int16_t)((uint16_t)resp[6] | ((uint16_t)resp[7] << 8));
            if (have_last) {
                int16_t diff = (int16_t)(val - last_val);
                if (diff != 0) {
                    atomic_fetch_add(&s_delta_accum, (int)diff);
                }
            }
            last_val = val;
            have_last = true;
            fail_streak = 0;
        } else {
            if (++fail_streak >= 15) {
                ESP_LOGW(TAG, "Chain Encoder disconnected; will re-probe");
                atomic_store(&s_connected, false);
                continue;
            }
        }

        /* 2) Poll center button every 3rd cycle (~45 ms). */
        if ((poll_cycle % 3) == 0) {
            send_packet(s_enc_id, CMD_BTN_GET_STATUS, NULL, 0);
            if (wait_packet(s_enc_id, CMD_BTN_GET_STATUS, resp, &rlen, 25) && rlen >= 10) {
                bool down = (resp[6] != 0);
                if (down && !last_btn_down) {
                    atomic_store(&s_click_pending, true);
                }
                last_btn_down = down;
            }
        }

        /* 3) Push RGB LED color when updated (~20 Hz max). */
        if ((poll_cycle % 3) == 1 && atomic_exchange(&s_rgb_dirty, false)) {
            uint32_t c = atomic_load(&s_target_rgb);
            uint8_t rgb_args[5] = {
                0x00, 0x01,
                (uint8_t)((c >> 16) & 0xFF),
                (uint8_t)((c >> 8) & 0xFF),
                (uint8_t)(c & 0xFF),
            };
            send_packet(s_enc_id, CMD_SET_RGB_VALUE, rgb_args, sizeof(rgb_args));
            wait_packet(s_enc_id, CMD_SET_RGB_VALUE, resp, &rlen, 25);
        }

        poll_cycle++;
        vTaskDelay(pdMS_TO_TICKS(14));
    }
}

esp_err_t chain_encoder_init(void)
{
    const uart_config_t cfg = {
        .baud_rate = CHAIN_BAUD_RATE,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .rx_flow_ctrl_thresh = 0,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t err = uart_driver_install(CHAIN_UART_NUM, 512, 256, 0, NULL, 0);
    if (err != ESP_OK) return err;
    err = uart_param_config(CHAIN_UART_NUM, &cfg);
    if (err != ESP_OK) return err;

    BaseType_t ok = xTaskCreatePinnedToCore(chain_poll_task, "chain_enc", 4096, NULL, 6, NULL, 1);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}

bool chain_encoder_is_connected(void)
{
    return atomic_load(&s_connected);
}

int32_t chain_encoder_take_delta(void)
{
    return (int32_t)atomic_exchange(&s_delta_accum, 0);
}

bool chain_encoder_take_click(void)
{
    return atomic_exchange(&s_click_pending, false);
}

void chain_encoder_set_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    uint32_t packed = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
    uint32_t prev = atomic_exchange(&s_target_rgb, packed);
    if (prev != packed) {
        atomic_store(&s_rgb_dirty, true);
    }
}
