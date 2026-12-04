// SPDX-License-Identifier: MIT
#include "probe_hal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "driver/uart.h"
#include "eh_agent.h"
#include "esp_check.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#include "nvs.h"

static const char *TAG = "probe_hal";

/* StickS3 internal I2C & M5PM1 PMIC */
#define PIN_I2C_SDA             47
#define PIN_I2C_SCL             48
#define I2C_FREQ_HZ             100000
#define M5PM1_ADDR              0x6E
#define M5PM1_REG_DEVICE_ID     0x00
#define M5PM1_REG_PWR_SRC       0x04
#define M5PM1_REG_PWR_CFG       0x06
#define M5PM1_REG_HOLD_CFG      0x07
#define M5PM1_REG_I2C_CFG       0x09
#define M5PM1_REG_GPIO_MODE     0x10
#define M5PM1_REG_GPIO_OUT      0x11
#define M5PM1_REG_GPIO_IN       0x12
#define M5PM1_REG_GPIO_DRV      0x13
#define M5PM1_REG_GPIO_PUPD0    0x14
#define M5PM1_REG_GPIO_FUNC0    0x16
#define M5PM1_REG_VBAT_L        0x22
#define M5PM1_REG_VIN_L         0x24
#define M5PM1_PWR_CFG_LDO_EN    BIT(2)
#define M5PM1_PWR_CFG_BOOST_EN  BIT(3)
#define M5PM1_PWR_CFG_LED_CTRL  BIT(4)
#define M5PM1_HOLD_CFG_LDO_HOLD BIT(5)
#define M5PM1_HOLD_CFG_BST_HOLD BIT(6)
#define M5PM1_GPIO0_CHG_STAT    BIT(0)
#define M5PM1_GPIO2_L3B_EN      BIT(2)
#define M5PM1_GPIO_FUNC_MASK(p) (0x03U << ((p) * 2))
#define M5PM1_GPIO_FUNC_GPIO(p) (0x00U << ((p) * 2))
#define M5PM1_GPIO_PUPD_MASK(p) (0x03U << ((p) * 2))
#define M5PM1_GPIO_PUPD_UP(p)   (0x01U << ((p) * 2))

/* StickS3 ST7789P3 135x240 portrait panel */
#define LCD_GPIO_MOSI 39
#define LCD_GPIO_SCLK 40
#define LCD_GPIO_CS   41
#define LCD_GPIO_DC   45
#define LCD_GPIO_RST  21
#define LCD_GPIO_BL   38
#define LCD_NATIVE_W  135
#define LCD_NATIVE_H  240
#define LCD_GAP_X     52
#define LCD_GAP_Y     40
#define LCD_SPI_HZ    (40 * 1000 * 1000)

#define BOARD_KEY1_GPIO 11
#define BOARD_KEY2_GPIO 12
#define TARGET_UART_NUM UART_NUM_1

#define NVS_PROBE_NS   "esp_probe"
#define NVS_PROBE_PINS "pins_v1"

static i2c_master_bus_handle_t s_i2c_bus;
static i2c_master_dev_handle_t s_pmic_dev;
static esp_lcd_panel_handle_t s_panel;
static uint16_t *s_canvas;
static uint16_t *s_fb;
static bool s_flipped = false;
static bool s_ext5v_on = false;

static SemaphoreHandle_t s_lock;
static probe_pin_config_t s_cfg;
static bool s_uart_installed = false;
static bool s_rst_state = false;
static bool s_boot_state = false;
static bool s_pwr_state = false;

static esp_err_t pm1_read(uint8_t reg, uint8_t *val)
{
    return i2c_master_transmit_receive(s_pmic_dev, &reg, 1, val, 1, 100);
}

static esp_err_t pm1_read16(uint8_t reg_l, uint16_t *val)
{
    uint8_t buf[2] = {0, 0};
    esp_err_t err = i2c_master_transmit_receive(s_pmic_dev, &reg_l, 1, buf, 2, 100);
    if (err == ESP_OK) {
        *val = (uint16_t)(((uint16_t)buf[1] << 8) | buf[0]);
    }
    return err;
}

static esp_err_t pm1_write(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(s_pmic_dev, buf, sizeof(buf), 100);
}

static esp_err_t pm1_update(uint8_t reg, uint8_t clear_mask, uint8_t set_mask)
{
    uint8_t v = 0;
    ESP_RETURN_ON_ERROR(pm1_read(reg, &v), TAG, "pm1 read 0x%02x", reg);
    v = (uint8_t)((v & ~clear_mask) | set_mask);
    return pm1_write(reg, v);
}

static esp_err_t init_pmic(void)
{
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_1,
        .sda_io_num = PIN_I2C_SDA,
        .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags = {.enable_internal_pullup = true},
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &s_i2c_bus), TAG, "i2c bus");

    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = M5PM1_ADDR,
        .scl_speed_hz = I2C_FREQ_HZ,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_i2c_bus, &dev_cfg, &s_pmic_dev), TAG, "add pmic");

    uint8_t id = 0;
    ESP_RETURN_ON_ERROR(pm1_read(M5PM1_REG_DEVICE_ID, &id), TAG, "pmic id");
    ESP_LOGI(TAG, "M5PM1 id=0x%02x", id);

    /* Keep BOOST_EN (EXT_5V) OFF by default for target safety; enable LDO + LCD L3B. */
    uint8_t pwr = 0, hold = 0;
    ESP_RETURN_ON_ERROR(pm1_read(M5PM1_REG_PWR_CFG, &pwr), TAG, "read pwr");
    ESP_RETURN_ON_ERROR(pm1_read(M5PM1_REG_HOLD_CFG, &hold), TAG, "read hold");
    pwr = (uint8_t)((pwr | M5PM1_PWR_CFG_LDO_EN) & ~(M5PM1_PWR_CFG_BOOST_EN | M5PM1_PWR_CFG_LED_CTRL));
    hold = (uint8_t)((hold | M5PM1_HOLD_CFG_LDO_HOLD) & ~M5PM1_HOLD_CFG_BST_HOLD);
    ESP_ERROR_CHECK_WITHOUT_ABORT(pm1_write(M5PM1_REG_PWR_CFG, pwr));
    ESP_ERROR_CHECK_WITHOUT_ABORT(pm1_write(M5PM1_REG_HOLD_CFG, hold));
    s_ext5v_on = false;

    /* Configure PM1 GPIO0 (PYG0_CHG_STAT) as input with pull-up (active-low charging). */
    ESP_ERROR_CHECK_WITHOUT_ABORT(pm1_update(M5PM1_REG_GPIO_FUNC0, M5PM1_GPIO_FUNC_MASK(0), M5PM1_GPIO_FUNC_GPIO(0)));
    ESP_ERROR_CHECK_WITHOUT_ABORT(pm1_update(M5PM1_REG_GPIO_MODE, M5PM1_GPIO0_CHG_STAT, 0));
    ESP_ERROR_CHECK_WITHOUT_ABORT(pm1_update(M5PM1_REG_GPIO_PUPD0, M5PM1_GPIO_PUPD_MASK(0), M5PM1_GPIO_PUPD_UP(0)));

    ESP_ERROR_CHECK_WITHOUT_ABORT(pm1_update(M5PM1_REG_GPIO_FUNC0, M5PM1_GPIO_FUNC_MASK(2), M5PM1_GPIO_FUNC_GPIO(2)));
    ESP_ERROR_CHECK_WITHOUT_ABORT(pm1_update(M5PM1_REG_GPIO_MODE, 0, M5PM1_GPIO2_L3B_EN));
    ESP_ERROR_CHECK_WITHOUT_ABORT(pm1_update(M5PM1_REG_GPIO_DRV, M5PM1_GPIO2_L3B_EN, 0));
    ESP_ERROR_CHECK_WITHOUT_ABORT(pm1_update(M5PM1_REG_GPIO_OUT, 0, M5PM1_GPIO2_L3B_EN));
    ESP_ERROR_CHECK_WITHOUT_ABORT(pm1_write(M5PM1_REG_I2C_CFG, 0x00));
    return ESP_OK;
}

static esp_err_t init_lcd(void)
{
    s_canvas = (uint16_t *)heap_caps_malloc(PROBE_CANVAS_W * PROBE_CANVAS_H * sizeof(uint16_t),
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_canvas) {
        s_canvas = (uint16_t *)heap_caps_malloc(PROBE_CANVAS_W * PROBE_CANVAS_H * sizeof(uint16_t),
                                                MALLOC_CAP_8BIT);
    }
    s_fb = (uint16_t *)heap_caps_malloc(LCD_NATIVE_W * LCD_NATIVE_H * sizeof(uint16_t), MALLOC_CAP_DMA);
    ESP_RETURN_ON_FALSE(s_canvas && s_fb, ESP_ERR_NO_MEM, TAG, "fb alloc");
    memset(s_canvas, 0, PROBE_CANVAS_W * PROBE_CANVAS_H * sizeof(uint16_t));
    memset(s_fb, 0, LCD_NATIVE_W * LCD_NATIVE_H * sizeof(uint16_t));

    const spi_bus_config_t bus_cfg = {
        .mosi_io_num = LCD_GPIO_MOSI,
        .miso_io_num = -1,
        .sclk_io_num = LCD_GPIO_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_NATIVE_W * LCD_NATIVE_H * sizeof(uint16_t),
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI2_HOST, &bus_cfg, SPI_DMA_CH_AUTO), TAG, "spi init");

    const esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = LCD_GPIO_DC,
        .cs_gpio_num = LCD_GPIO_CS,
        .pclk_hz = LCD_SPI_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 4,
    };
    esp_lcd_panel_io_handle_t io = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_cfg, &io), TAG, "panel io");

    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = LCD_GPIO_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7789(io, &panel_cfg, &s_panel), TAG, "st7789");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "lcd reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "lcd init");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(s_panel, true), TAG, "lcd invert");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(s_panel, LCD_GAP_X, LCD_GAP_Y), TAG, "lcd gap");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, true), TAG, "lcd on");

    const ledc_timer_config_t tcfg = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_8_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 4000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&tcfg), TAG, "ledc timer");
    const ledc_channel_config_t ccfg = {
        .gpio_num = LCD_GPIO_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_0,
        .duty = 210,
        .hpoint = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&ccfg), TAG, "ledc ch");
    return ESP_OK;
}

int probe_hal_init(void)
{
    s_lock = xSemaphoreCreateRecursiveMutex();
    if (!s_lock) return -1;

    if (init_pmic() != ESP_OK) return -1;
    vTaskDelay(pdMS_TO_TICKS(50));

    const gpio_config_t btn_io = {
        .pin_bit_mask = (1ULL << BOARD_KEY1_GPIO) | (1ULL << BOARD_KEY2_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&btn_io) != ESP_OK) return -1;
    if (init_lcd() != ESP_OK) return -1;
    return 0;
}

uint64_t probe_hal_millis(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000ULL);
}

void probe_hal_delay_ms(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

bool probe_hal_pin_allowed(int gpio)
{
    /* StickS3 safe exposed non-strapping pins: Hat2-Bus (1,2,4,5,6,7,8,43,44) + Grove PORT.A (9,10). */
    switch (gpio) {
    case 1: case 2: case 4: case 5: case 6: case 7: case 8:
    case 9: case 10: case 43: case 44:
        return true;
    default:
        return false;
    }
}

static void configure_ctrl_gpio(int pin, bool active_low, bool asserted)
{
    if (pin < 0) return;
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << pin,
        .mode = active_low ? GPIO_MODE_OUTPUT_OD : GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
    int level = active_low ? (asserted ? 0 : 1) : (asserted ? 1 : 0);
    gpio_set_level((gpio_num_t)pin, level);
}

int probe_hal_target_configure(const probe_pin_config_t *cfg)
{
    if (!cfg) return -1;
    s_cfg = *cfg;

    if (s_uart_installed) {
        uart_driver_delete(TARGET_UART_NUM);
        s_uart_installed = false;
    }

    uart_config_t ucfg = {
        .baud_rate = (int)cfg->console_baud,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    if (uart_driver_install(TARGET_UART_NUM, 8192, 4096, 0, NULL, 0) != ESP_OK) return -1;
    if (uart_param_config(TARGET_UART_NUM, &ucfg) != ESP_OK) return -1;
    if (uart_set_pin(TARGET_UART_NUM, cfg->tx_pin, cfg->rx_pin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) {
        return -1;
    }
    s_uart_installed = true;

    s_rst_state = false;
    s_boot_state = false;
    s_pwr_state = false;
    configure_ctrl_gpio(cfg->rst_pin, cfg->rst_active_low, false);
    configure_ctrl_gpio(cfg->boot_pin, cfg->boot_active_low, false);
    if (cfg->pwr_pin >= 0) {
        configure_ctrl_gpio(cfg->pwr_pin, !cfg->pwr_active_high, false);
    }
    return 0;
}

int probe_hal_uart_set_baud(uint32_t baud)
{
    if (!s_uart_installed) return -1;
    return uart_set_baudrate(TARGET_UART_NUM, baud) == ESP_OK ? 0 : -1;
}

int probe_hal_uart_write(const uint8_t *data, size_t len, uint32_t timeout_ms)
{
    if (!s_uart_installed) return -1;
    int wr = uart_write_bytes(TARGET_UART_NUM, (const char *)data, len);
    if (wr > 0 && timeout_ms > 0) {
        uart_wait_tx_done(TARGET_UART_NUM, pdMS_TO_TICKS(timeout_ms));
    }
    return wr;
}

int probe_hal_uart_read(uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    if (!s_uart_installed) return -1;
    return uart_read_bytes(TARGET_UART_NUM, buf, len, pdMS_TO_TICKS(timeout_ms));
}

void probe_hal_uart_flush_rx(void)
{
    if (s_uart_installed) {
        uart_flush_input(TARGET_UART_NUM);
    }
}

void probe_hal_uart_set_hiz(bool hiz)
{
    if (hiz) {
        if (s_uart_installed) {
            uart_driver_delete(TARGET_UART_NUM);
            s_uart_installed = false;
        }
        gpio_config_t io = {
            .pin_bit_mask = (1ULL << s_cfg.tx_pin) | (1ULL << s_cfg.rx_pin),
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        gpio_config(&io);
    } else if (!s_uart_installed) {
        probe_hal_target_configure(&s_cfg);
    }
}

void probe_hal_set_rst(bool asserted)
{
    s_rst_state = asserted;
    int level = s_cfg.rst_active_low ? (asserted ? 0 : 1) : (asserted ? 1 : 0);
    gpio_set_level((gpio_num_t)s_cfg.rst_pin, level);
}

void probe_hal_set_boot(bool asserted)
{
    s_boot_state = asserted;
    int level = s_cfg.boot_active_low ? (asserted ? 0 : 1) : (asserted ? 1 : 0);
    gpio_set_level((gpio_num_t)s_cfg.boot_pin, level);
}

void probe_hal_set_pwr(bool asserted)
{
    if (s_cfg.pwr_pin < 0) return;
    s_pwr_state = asserted;
    int level = s_cfg.pwr_active_high ? (asserted ? 1 : 0) : (asserted ? 0 : 1);
    gpio_set_level((gpio_num_t)s_cfg.pwr_pin, level);
}

bool probe_hal_get_rst(void)  { return s_rst_state; }
bool probe_hal_get_boot(void) { return s_boot_state; }
bool probe_hal_get_pwr(void)  { return s_pwr_state; }

int probe_hal_set_ext5v(bool enabled)
{
    if (!s_pmic_dev) return -1;
    esp_err_t e1 = pm1_update(M5PM1_REG_PWR_CFG,
                              enabled ? 0 : M5PM1_PWR_CFG_BOOST_EN,
                              enabled ? M5PM1_PWR_CFG_BOOST_EN : 0);
    esp_err_t e2 = pm1_update(M5PM1_REG_HOLD_CFG,
                              enabled ? 0 : M5PM1_HOLD_CFG_BST_HOLD,
                              enabled ? M5PM1_HOLD_CFG_BST_HOLD : 0);
    if (e1 == ESP_OK && e2 == ESP_OK) {
        s_ext5v_on = enabled;
        return 0;
    }
    return -1;
}

bool probe_hal_get_ext5v(void)
{
    return s_ext5v_on;
}

int probe_hal_config_load(probe_pin_config_t *cfg)
{
    nvs_handle_t h;
    if (nvs_open(NVS_PROBE_NS, NVS_READONLY, &h) != ESP_OK) return -1;
    size_t sz = sizeof(*cfg);
    esp_err_t err = nvs_get_blob(h, NVS_PROBE_PINS, cfg, &sz);
    nvs_close(h);
    return (err == ESP_OK && sz == sizeof(*cfg)) ? 0 : -1;
}

int probe_hal_config_save(const probe_pin_config_t *cfg)
{
    nvs_handle_t h;
    if (nvs_open(NVS_PROBE_NS, NVS_READWRITE, &h) != ESP_OK) return -1;
    esp_err_t err = nvs_set_blob(h, NVS_PROBE_PINS, cfg, sizeof(*cfg));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err == ESP_OK ? 0 : -1;
}

int probe_hal_http_stream(const char *url,
                          const char *auth_header,
                          probe_http_chunk_cb_t cb,
                          void *ctx,
                          int *out_status_code,
                          size_t *out_bytes_read)
{
    esp_http_client_config_t hcfg = {
        .url = url,
        .timeout_ms = 20000,
        .buffer_size = 4096,
        .buffer_size_tx = 1024,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .max_redirection_count = 4,
    };
    esp_http_client_handle_t client = esp_http_client_init(&hcfg);
    if (!client) return -1;

    if (auth_header && auth_header[0]) {
        esp_http_client_set_header(client, "Authorization", auth_header);
    }

    int rc = -1;
    size_t total_read = 0;
    if (esp_http_client_open(client, 0) == ESP_OK) {
        int content_len = (int)esp_http_client_fetch_headers(client);
        int status = esp_http_client_get_status_code(client);
        if (out_status_code) *out_status_code = status;
        if (status >= 200 && status < 300) {
            uint8_t *buf = (uint8_t *)malloc(4096);
            if (buf) {
                rc = 0;
                for (;;) {
                    int n = esp_http_client_read(client, (char *)buf, 4096);
                    if (n < 0) {
                        rc = -1;
                        break;
                    }
                    if (n == 0) break;
                    total_read += (size_t)n;
                    if (cb && cb(buf, (size_t)n, content_len, ctx) != 0) {
                        rc = -1;
                        break;
                    }
                }
                free(buf);
            }
        }
        esp_http_client_close(client);
    }
    esp_http_client_cleanup(client);
    if (out_bytes_read) *out_bytes_read = total_read;
    return rc;
}

void probe_hal_sha256_init(probe_sha256_ctx_t *ctx)
{
    _Static_assert(sizeof(mbedtls_sha256_context) <= sizeof(ctx->opaque),
                   "probe_sha256_ctx_t opaque buffer too small");
    mbedtls_sha256_context *m = (mbedtls_sha256_context *)ctx->opaque;
    mbedtls_sha256_init(m);
    mbedtls_sha256_starts(m, 0);
}

void probe_hal_sha256_update(probe_sha256_ctx_t *ctx, const uint8_t *data, size_t len)
{
    mbedtls_sha256_context *m = (mbedtls_sha256_context *)ctx->opaque;
    mbedtls_sha256_update(m, data, len);
}

void probe_hal_sha256_final(probe_sha256_ctx_t *ctx, uint8_t out32[32])
{
    mbedtls_sha256_context *m = (mbedtls_sha256_context *)ctx->opaque;
    mbedtls_sha256_finish(m, out32);
    mbedtls_sha256_free(m);
}

uint16_t *probe_hal_canvas(void)
{
    return s_canvas;
}

void probe_hal_present(void)
{
    if (!s_panel || !s_canvas || !s_fb) return;
    const uint16_t *src = s_canvas;
    uint16_t *dst = s_fb;
    if (!s_flipped) {
        for (int y = 0; y < PROBE_CANVAS_H; ++y) {
            const uint16_t *row = src + y * PROBE_CANVAS_W;
            int dst_x = PROBE_CANVAS_H - 1 - y;
            for (int x = 0; x < PROBE_CANVAS_W; ++x) {
                dst[x * LCD_NATIVE_W + dst_x] = row[x];
            }
        }
    } else {
        for (int y = 0; y < PROBE_CANVAS_H; ++y) {
            const uint16_t *row = src + y * PROBE_CANVAS_W;
            int dst_x = y;
            for (int x = 0; x < PROBE_CANVAS_W; ++x) {
                dst[(PROBE_CANVAS_W - 1 - x) * LCD_NATIVE_W + dst_x] = row[x];
            }
        }
    }
    esp_lcd_panel_draw_bitmap(s_panel, 0, 0, LCD_NATIVE_W, LCD_NATIVE_H, s_fb);
}

void probe_hal_toggle_flip(void)
{
    s_flipped = !s_flipped;
    probe_hal_present();
}

bool probe_hal_key1_pressed(void) { return gpio_get_level(BOARD_KEY1_GPIO) == 0; }
bool probe_hal_key2_pressed(void) { return gpio_get_level(BOARD_KEY2_GPIO) == 0; }

void probe_hal_get_net_info(probe_net_info_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->hub_connected = eh_connected();
    out->tunnel_active = eh_tunnel_active();
    out->ext_5v_enabled = s_ext5v_on;

    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (sta) {
        esp_netif_ip_info_t ip;
        if (esp_netif_get_ip_info(sta, &ip) == ESP_OK && ip.ip.addr != 0) {
            out->wifi_connected = true;
            snprintf(out->ip_addr, sizeof(out->ip_addr), IPSTR, IP2STR(&ip.ip));
        }
    }
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        snprintf(out->ssid, sizeof(out->ssid), "%s", (const char *)ap.ssid);
    }
}

void probe_hal_get_battery(probe_battery_info_t *out)
{
    if (!out) return;
    static probe_battery_info_t s_cached;
    static uint64_t s_last_ms = 0;

    uint64_t now = probe_hal_millis();
    if (s_last_ms != 0 && (now - s_last_ms) < 1000 && s_cached.valid) {
        *out = s_cached;
        return;
    }

    probe_battery_info_t info;
    memset(&info, 0, sizeof(info));
    if (s_pmic_dev) {
        uint16_t vbat = 0, vin = 0;
        uint8_t pwr_src = 0, gpio_in = 0xFF;
        if (pm1_read16(M5PM1_REG_VBAT_L, &vbat) == ESP_OK && vbat > 500 && vbat < 6000) {
            (void)pm1_read16(M5PM1_REG_VIN_L, &vin);
            (void)pm1_read(M5PM1_REG_PWR_SRC, &pwr_src);
            (void)pm1_read(M5PM1_REG_GPIO_IN, &gpio_in);

            info.valid = true;
            info.vbat_mv = vbat;
            info.vin_mv = vin;
            info.percent = probe_battery_mv_to_pct(vbat);
            info.charging = ((gpio_in & M5PM1_GPIO0_CHG_STAT) == 0);
            info.usb_powered = (vin >= 4300) || ((pwr_src & 0x01U) != 0);
            info.flash_allowed = (info.percent >= PROBE_MIN_FLASH_BATTERY_PCT);
            s_cached = info;
            s_last_ms = now;
        }
    }
    if (!info.valid) {
        info.flash_allowed = true; /* fail-open only if PMIC ADC unavailable */
    }
    *out = info;
}

void probe_hal_emit_event(const char *name, const char *json)
{
    eh_event(name, json);
}

void probe_hal_lock(void)
{
    if (s_lock) xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
}

void probe_hal_unlock(void)
{
    if (s_lock) xSemaphoreGiveRecursive(s_lock);
}

void *probe_hal_alloc_large(size_t size)
{
    void *p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(size);
}
