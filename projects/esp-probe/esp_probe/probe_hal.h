// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PROBE_CANVAS_W 240
#define PROBE_CANVAS_H 135

/* RGB565 pre-swapped for SPI ST7789 transmission (and decoded consistently in sim). */
#define PROBE_RGB565(r, g, b) \
    ((uint16_t)(__builtin_bswap16((((uint16_t)(r) & 0xF8U) << 8) | (((uint16_t)(g) & 0xFCU) << 3) | ((uint16_t)(b) >> 3))))

/* Default StickS3 Hat2-Bus 2.54mm header pinout (all safe non-strapping exposed GPIOs). */
#define PROBE_DEFAULT_TX_PIN   5  /* Hat2 Pin 2 -> Target RX0 */
#define PROBE_DEFAULT_RX_PIN   4  /* Hat2 Pin 4 <- Target TX0 */
#define PROBE_DEFAULT_RST_PIN  6  /* Hat2 Pin 6 -> Target RST/EN (via open-drain / NPN / opto) */
#define PROBE_DEFAULT_BOOT_PIN 7  /* Hat2 Pin 8 -> Target BOOT (via open-drain / NPN / opto) */
#define PROBE_DEFAULT_PWR_PIN  8  /* Hat2 Pin 9 -> Target POWER key opto / external load switch */
#define PROBE_DEFAULT_BAUD     115200
#define PROBE_DEFAULT_FLASH_BAUD 460800
#define PROBE_MIN_FLASH_BATTERY_PCT 30

typedef struct {
    bool valid;
    uint16_t vbat_mv;
    uint16_t vin_mv;
    uint8_t percent;
    bool charging;
    bool usb_powered;
    bool flash_allowed;
} probe_battery_info_t;

typedef struct {
    int tx_pin;
    int rx_pin;
    int rst_pin;
    int boot_pin;
    int pwr_pin;             /* -1 if unused */
    uint32_t console_baud;   /* Default 115200 */
    uint32_t flash_baud;     /* Default 460800 (up to 921600) */
    bool rst_active_low;     /* true: pull low (open-drain) to assert reset; false: drive high (NPN/opto input) */
    bool boot_active_low;    /* true: pull low (open-drain) to assert boot; false: drive high (NPN/opto input) */
    bool pwr_active_high;    /* true: drive high to press power opto / turn on switch */
    uint16_t reset_hold_ms;  /* Default 100 ms */
    uint16_t boot_hold_ms;   /* Default 60 ms */
} probe_pin_config_t;

typedef struct {
    bool wifi_connected;
    bool hub_connected;
    bool tunnel_active;
    bool ext_5v_enabled;
    char ip_addr[20];
    char ssid[36];
} probe_net_info_t;

/* Callback invoked for each streamed chunk from HTTP download. Return 0 to continue, <0 to abort. */
typedef int (*probe_http_chunk_cb_t)(const uint8_t *data, size_t len, int total_len, void *ctx);

/* Platform HAL (implemented by probe_hal_esp32.c on StickS3, or probe_hal_sim.c on host). */
int probe_hal_init(void);
uint64_t probe_hal_millis(void);
void probe_hal_delay_ms(uint32_t ms);

/* Safe exposed GPIO validation for M5Stack StickS3 Hat2 + Grove Port A. */
bool probe_hal_pin_allowed(int gpio);

/* Target UART + control GPIO operations. */
int probe_hal_target_configure(const probe_pin_config_t *cfg);
int probe_hal_uart_set_baud(uint32_t baud);
int probe_hal_uart_write(const uint8_t *data, size_t len, uint32_t timeout_ms);
int probe_hal_uart_read(uint8_t *buf, size_t len, uint32_t timeout_ms);
void probe_hal_uart_flush_rx(void);
void probe_hal_uart_set_hiz(bool hiz);

/* Asserted=true means "button/signal active" (polarity applied per cfg). */
void probe_hal_set_rst(bool asserted);
void probe_hal_set_boot(bool asserted);
void probe_hal_set_pwr(bool asserted);
bool probe_hal_get_rst(void);
bool probe_hal_get_boot(void);
bool probe_hal_get_pwr(void);

/* M5PM1 EXT_5V boost output control (default OFF for safety). */
int probe_hal_set_ext5v(bool enabled);
bool probe_hal_get_ext5v(void);

/* Persistent pin config load/save (NVS on ESP32, memory/file in sim). */
int probe_hal_config_load(probe_pin_config_t *cfg);
int probe_hal_config_save(const probe_pin_config_t *cfg);

/* HTTP(S) streaming download for flash_url / flash_plan. */
int probe_hal_http_stream(const char *url,
                          const char *auth_header,
                          probe_http_chunk_cb_t cb,
                          void *ctx,
                          int *out_status_code,
                          size_t *out_bytes_read);

/* SHA-256 helper (mbedtls on ESP32, pure C / openssl in sim). */
typedef struct {
    uint64_t opaque[32];
} probe_sha256_ctx_t;

void probe_hal_sha256_init(probe_sha256_ctx_t *ctx);
void probe_hal_sha256_update(probe_sha256_ctx_t *ctx, const uint8_t *data, size_t len);
void probe_hal_sha256_final(probe_sha256_ctx_t *ctx, uint8_t out32[32]);

/* Display & buttons (240x135 RGB565 landscape canvas). */
uint16_t *probe_hal_canvas(void);
void probe_hal_present(void);
void probe_hal_toggle_flip(void);
bool probe_hal_key1_pressed(void);
bool probe_hal_key2_pressed(void);

/* Network / EspHub status, battery telemetry, and event reporting. */
void probe_hal_get_net_info(probe_net_info_t *out);
void probe_hal_get_battery(probe_battery_info_t *out);
uint8_t probe_battery_mv_to_pct(uint16_t mv);
void probe_hal_emit_event(const char *name, const char *json);

/* Mutex for thread-safe engine/log access. */
void probe_hal_lock(void);
void probe_hal_unlock(void);

/* Log ring buffer allocator (prefers PSRAM on StickS3). */
void *probe_hal_alloc_large(size_t size);

#ifdef __cplusplus
}
#endif
