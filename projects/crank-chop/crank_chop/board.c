#include "board.h"

#include <string.h>
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "board";

/* Internal I2C (M5PM1 @ 0x6E, ES8311 @ 0x18, BMI270 @ 0x68). */
#define PIN_I2C_SDA 47
#define PIN_I2C_SCL 48
#define I2C_FREQ_HZ 100000

#define M5PM1_ADDR              0x6E
#define M5PM1_REG_DEVICE_ID     0x00
#define M5PM1_REG_PWR_CFG       0x06
#define M5PM1_REG_HOLD_CFG      0x07
#define M5PM1_REG_I2C_CFG       0x09
#define M5PM1_REG_GPIO_MODE     0x10
#define M5PM1_REG_GPIO_OUT      0x11
#define M5PM1_REG_GPIO_DRV      0x13
#define M5PM1_REG_GPIO_FUNC0    0x16
#define M5PM1_REG_AW8737A_PULSE 0x53

#define M5PM1_PWR_CFG_LDO_EN    BIT(2)
#define M5PM1_PWR_CFG_BOOST_EN  BIT(3) /* Grove 5V output for Chain Encoder */
#define M5PM1_PWR_CFG_LED_CTRL  BIT(4)
#define M5PM1_HOLD_CFG_LDO_HOLD BIT(5)
#define M5PM1_HOLD_CFG_BST_HOLD BIT(6)
#define M5PM1_GPIO2_L3B_EN      BIT(2)
#define M5PM1_GPIO3_SPK_PULSE   BIT(3)
#define M5PM1_GPIO_FUNC_MASK(p) (0x03U << ((p) * 2))
#define M5PM1_GPIO_FUNC_GPIO(p) (0x00U << ((p) * 2))

/* ST7789P3 135x240 native portrait panel on StickS3. */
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

static i2c_master_bus_handle_t s_i2c_bus;
static i2c_master_dev_handle_t s_pmic_dev;
static esp_lcd_panel_handle_t s_panel;
static uint16_t *s_canvas;  /* 240x135 landscape */
static uint16_t *s_fb;      /* 135x240 native DMA buffer */
static bool s_flipped;

static esp_err_t pm1_read(uint8_t reg, uint8_t *val)
{
    return i2c_master_transmit_receive(s_pmic_dev, &reg, 1, val, 1, 100);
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
    ESP_LOGI(TAG, "M5PM1 found id=0x%02x", id);

    uint8_t pwr = 0;
    uint8_t hold = 0;
    ESP_RETURN_ON_ERROR(pm1_read(M5PM1_REG_PWR_CFG, &pwr), TAG, "read pwr");
    ESP_RETURN_ON_ERROR(pm1_read(M5PM1_REG_HOLD_CFG, &hold), TAG, "read hold");

    /* Enable LDO (internal 3.3V) + BOOST (Grove 5V output for Chain Encoder). */
    pwr = (uint8_t)((pwr | M5PM1_PWR_CFG_LDO_EN | M5PM1_PWR_CFG_BOOST_EN) & ~M5PM1_PWR_CFG_LED_CTRL);
    hold = (uint8_t)(hold | M5PM1_HOLD_CFG_LDO_HOLD | M5PM1_HOLD_CFG_BST_HOLD);
    ESP_ERROR_CHECK_WITHOUT_ABORT(pm1_write(M5PM1_REG_PWR_CFG, pwr));
    ESP_ERROR_CHECK_WITHOUT_ABORT(pm1_write(M5PM1_REG_HOLD_CFG, hold));

    /* Enable LCD L3B power domain (PM1 GPIO2 high). */
    ESP_ERROR_CHECK_WITHOUT_ABORT(pm1_update(M5PM1_REG_GPIO_FUNC0, M5PM1_GPIO_FUNC_MASK(2), M5PM1_GPIO_FUNC_GPIO(2)));
    ESP_ERROR_CHECK_WITHOUT_ABORT(pm1_update(M5PM1_REG_GPIO_MODE, 0, M5PM1_GPIO2_L3B_EN));
    ESP_ERROR_CHECK_WITHOUT_ABORT(pm1_update(M5PM1_REG_GPIO_DRV, M5PM1_GPIO2_L3B_EN, 0));
    ESP_ERROR_CHECK_WITHOUT_ABORT(pm1_update(M5PM1_REG_GPIO_OUT, 0, M5PM1_GPIO2_L3B_EN));
    ESP_ERROR_CHECK_WITHOUT_ABORT(pm1_write(M5PM1_REG_I2C_CFG, 0x00));

    ESP_LOGI(TAG, "M5PM1 power ready (LDO + Grove 5V BOOST + LCD L3B enabled)");
    return ESP_OK;
}

static esp_err_t init_buttons(void)
{
    const gpio_config_t io = {
        .pin_bit_mask = (1ULL << BOARD_KEY1_GPIO) | (1ULL << BOARD_KEY2_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    return gpio_config(&io);
}

static esp_err_t init_lcd(void)
{
    s_canvas = heap_caps_malloc(CANVAS_W * CANVAS_H * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_canvas) {
        s_canvas = heap_caps_malloc(CANVAS_W * CANVAS_H * sizeof(uint16_t), MALLOC_CAP_8BIT);
    }
    s_fb = heap_caps_malloc(LCD_NATIVE_W * LCD_NATIVE_H * sizeof(uint16_t), MALLOC_CAP_DMA);
    ESP_RETURN_ON_FALSE(s_canvas && s_fb, ESP_ERR_NO_MEM, TAG, "fb alloc");
    memset(s_canvas, 0, CANVAS_W * CANVAS_H * sizeof(uint16_t));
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
        .duty = 0,
        .hpoint = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&ccfg), TAG, "ledc ch");

    board_present();
    vTaskDelay(pdMS_TO_TICKS(30));
    board_set_backlight(210);
    ESP_LOGI(TAG, "ST7789 LCD ready (240x135 landscape)");
    return ESP_OK;
}

esp_err_t board_init(void)
{
    ESP_RETURN_ON_ERROR(init_pmic(), TAG, "pmic");
    vTaskDelay(pdMS_TO_TICKS(50));
    ESP_RETURN_ON_ERROR(init_buttons(), TAG, "buttons");
    ESP_RETURN_ON_ERROR(init_lcd(), TAG, "lcd");
    return ESP_OK;
}

i2c_master_bus_handle_t board_i2c_bus(void)
{
    return s_i2c_bus;
}

esp_err_t board_speaker_set_enabled(bool enabled)
{
    ESP_RETURN_ON_FALSE(s_pmic_dev != NULL, ESP_ERR_INVALID_STATE, TAG, "no pmic");
    ESP_RETURN_ON_ERROR(pm1_update(M5PM1_REG_GPIO_FUNC0, M5PM1_GPIO_FUNC_MASK(3), M5PM1_GPIO_FUNC_GPIO(3)), TAG, "spk func");
    ESP_RETURN_ON_ERROR(pm1_update(M5PM1_REG_GPIO_MODE, 0, M5PM1_GPIO3_SPK_PULSE), TAG, "spk mode");
    ESP_RETURN_ON_ERROR(pm1_update(M5PM1_REG_GPIO_DRV, M5PM1_GPIO3_SPK_PULSE, 0), TAG, "spk drv");

    uint8_t pulses = enabled ? 2 : 0;
    uint8_t pulse_reg = (uint8_t)(0x80U | (pulses << 5) | 3U);
    ESP_RETURN_ON_ERROR(pm1_write(M5PM1_REG_AW8737A_PULSE, pulse_reg), TAG, "spk pulse");
    esp_rom_delay_us(20000);
    ESP_RETURN_ON_ERROR(pm1_update(M5PM1_REG_GPIO_OUT,
                                   enabled ? 0 : M5PM1_GPIO3_SPK_PULSE,
                                   enabled ? M5PM1_GPIO3_SPK_PULSE : 0),
                        TAG, "spk out");
    return ESP_OK;
}

uint16_t *board_canvas(void)
{
    return s_canvas;
}

void board_present(void)
{
    if (!s_panel || !s_canvas || !s_fb) return;

    const uint16_t *src = s_canvas;
    uint16_t *dst = s_fb;

    if (!s_flipped) {
        /* 90 deg CW: USB/KEY1 right-friendly landscape */
        for (int y = 0; y < CANVAS_H; ++y) {
            const uint16_t *row = src + y * CANVAS_W;
            const int dx = (LCD_NATIVE_W - 1) - y;
            for (int x = 0; x < CANVAS_W; ++x) {
                dst[x * LCD_NATIVE_W + dx] = row[x];
            }
        }
    } else {
        /* 90 deg CCW: flipped 180 deg for opposite hand */
        for (int y = 0; y < CANVAS_H; ++y) {
            const uint16_t *row = src + y * CANVAS_W;
            for (int x = 0; x < CANVAS_W; ++x) {
                dst[((CANVAS_W - 1) - x) * LCD_NATIVE_W + y] = row[x];
            }
        }
    }

    esp_lcd_panel_draw_bitmap(s_panel, 0, 0, LCD_NATIVE_W, LCD_NATIVE_H, s_fb);
}

void board_toggle_flip(void)
{
    s_flipped = !s_flipped;
}

void board_set_backlight(uint8_t duty_0_255)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty_0_255);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

bool board_key1_pressed(void)
{
    return gpio_get_level(BOARD_KEY1_GPIO) == 0;
}

bool board_key2_pressed(void)
{
    return gpio_get_level(BOARD_KEY2_GPIO) == 0;
}
