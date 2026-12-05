// SPDX-License-Identifier: MIT
#include "led_board.h"

#include <assert.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led_logic.h"
#include "led_ui.h"
#include "lvgl.h"

static const char *TAG = "board";

#define LCD_HOST SPI2_HOST
#define LVGL_TICK_MS 2
#define LVGL_BUF_LINES 40

static esp_lcd_panel_io_handle_t s_lcd_io;
static esp_lcd_panel_handle_t s_panel;
static lv_disp_drv_t s_disp_drv;
static volatile bool s_lvgl_flushing; // Only LVGL transfers report back to LVGL

// ---------------------------------------------------------------- M5PM1 ---

// Registers from m5stack/M5PM1 (src/M5PM1.h).
#define PM1_ADDR 0x6E
#define PM1_I2C_HZ 100000
#define PM1_REG_I2C_CFG 0x09
#define PM1_REG_GPIO_MODE 0x10  // 1 = output
#define PM1_REG_GPIO_OUT 0x11
#define PM1_REG_GPIO_DRV 0x13   // 1 = open drain
#define PM1_REG_GPIO_FUNC0 0x16 // Two bits per pin, 00 = GPIO
#define PM1_G2_L3B_EN (1 << 2)    // LCD power rail
#define PM1_G3_SPK_PULSE (1 << 3) // Speaker amplifier
#define PM1_WAKE_MS 200           // The PM1 may sleep until the first I2C transfer

static i2c_master_dev_handle_t s_pm1;

static esp_err_t pm1_write(uint8_t reg, uint8_t value)
{
    const uint8_t buf[2] = {reg, value};
    return i2c_master_transmit(s_pm1, buf, sizeof(buf), 50);
}

static esp_err_t pm1_update(uint8_t reg, uint8_t clear, uint8_t set)
{
    uint8_t value;
    esp_err_t err = i2c_master_transmit_receive(s_pm1, &reg, 1, &value, 1, 50);
    if (err != ESP_OK) return err;
    return pm1_write(reg, (uint8_t)((value & ~clear) | set));
}

// The same register writes as M5GFX's StickS3 power-on (board_detect/m5/pmic_ops.hpp:
// PM1 G2 drives L3B_EN high to power the LCD) and M5Unified's StickS3 begin() (PM1 G3,
// the speaker amplifier, held low). Power key, shutdown and reset settings are untouched.
static void lcd_power_on(void)
{
    i2c_master_bus_handle_t bus;
    const i2c_master_bus_config_t bus_config = {
        .i2c_port = I2C_NUM_1,
        .sda_io_num = PIN_I2C_SDA,
        .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_config, &bus));
    const i2c_device_config_t dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = PM1_ADDR,
        .scl_speed_hz = PM1_I2C_HZ,
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &dev_config, &s_pm1));

    esp_err_t err = ESP_FAIL;
    for (int64_t start = esp_timer_get_time(); err != ESP_OK && esp_timer_get_time() - start < PM1_WAKE_MS * 1000;) {
        err = pm1_write(PM1_REG_I2C_CFG, 0x00); // No I2C sleep
        if (err != ESP_OK) vTaskDelay(pdMS_TO_TICKS(5));
    }
    if (err == ESP_OK) err = pm1_update(PM1_REG_GPIO_FUNC0, 0x30 | 0xC0, 0);
    if (err == ESP_OK) err = pm1_update(PM1_REG_GPIO_MODE, 0, PM1_G2_L3B_EN | PM1_G3_SPK_PULSE);
    if (err == ESP_OK) err = pm1_update(PM1_REG_GPIO_DRV, PM1_G2_L3B_EN | PM1_G3_SPK_PULSE, 0);
    if (err == ESP_OK) err = pm1_update(PM1_REG_GPIO_OUT, PM1_G3_SPK_PULSE, PM1_G2_L3B_EN);
    if (err != ESP_OK) ESP_LOGE(TAG, "M5PM1 did not answer, the screen may stay dark: %s", esp_err_to_name(err));

    i2c_master_bus_rm_device(s_pm1);
    i2c_del_master_bus(bus);
}

// --------------------------------------------------------------- ST7789 ---

static bool lcd_color_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *edata, void *ctx)
{
    (void)io;
    (void)edata;
    (void)ctx;
    if (s_lvgl_flushing) {
        s_lvgl_flushing = false;
        lv_disp_flush_ready(&s_disp_drv);
    }
    return false;
}

static void lcd_init(void *clear_buffer, size_t clear_lines)
{
    const spi_bus_config_t bus = {
        .mosi_io_num = PIN_LCD_MOSI,
        .miso_io_num = -1,
        .sclk_io_num = PIN_LCD_SCK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LED_UI_WIDTH * LVGL_BUF_LINES * sizeof(lv_color_t),
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO));

    const esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = PIN_LCD_CS,
        .dc_gpio_num = PIN_LCD_DC,
        .spi_mode = 0,
        .pclk_hz = LCD_PCLK_HZ,
        .trans_queue_depth = 4,
        .on_color_trans_done = lcd_color_done,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_config, &s_lcd_io));

    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = PIN_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(s_lcd_io, &panel_config, &s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(s_panel, true));
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(s_panel, LCD_GAP_X, LCD_GAP_Y));

    // Clear the panel RAM before the display and the backlight come on. The buffer
    // stays zero, so queued transfers may share it.
    memset(clear_buffer, 0, LED_UI_WIDTH * clear_lines * sizeof(lv_color_t));
    for (int y = 0; y < LED_UI_HEIGHT; y += clear_lines) {
        int end = y + (int)clear_lines < LED_UI_HEIGHT ? y + (int)clear_lines : LED_UI_HEIGHT;
        ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(s_panel, 0, y, LED_UI_WIDTH, end, clear_buffer));
    }
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true)); // Waits for the queued transfers
}

// ------------------------------------------------------------ backlight ---

static void backlight_init(void)
{
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = (ledc_timer_bit_t)LED_BACKLIGHT_BITS,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = LCD_BL_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer));
    const ledc_channel_config_t channel = {
        .gpio_num = PIN_LCD_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&channel));
}

void led_board_set_backlight(uint16_t duty)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

// ------------------------------------------------------------------ LVGL ---

static void lvgl_flush(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *pixels)
{
    (void)drv;
    s_lvgl_flushing = true;
    ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(s_panel, area->x1, area->y1, area->x2 + 1, area->y2 + 1, pixels));
}

static void lvgl_tick(void *arg)
{
    (void)arg;
    lv_tick_inc(LVGL_TICK_MS);
}

static void lvgl_task(void *arg)
{
    (void)arg;
    while (1) {
        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

void led_board_start_lvgl(void)
{
    xTaskCreate(lvgl_task, "lvgl", 6144, NULL, 2, NULL);
}

// --------------------------------------------------------------- buttons ---

bool led_board_key1_pressed(void)
{
    return gpio_get_level(PIN_KEY1) == 0;
}

bool led_board_key2_pressed(void)
{
    return gpio_get_level(PIN_KEY2) == 0;
}

// ----------------------------------------------------------------- setup ---

void led_board_init(void)
{
    backlight_init(); // Dark until the panel is cleared

    const gpio_config_t keys = {
        .pin_bit_mask = (1ULL << PIN_KEY1) | (1ULL << PIN_KEY2),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&keys));

    lcd_power_on();

    const size_t buf_pixels = LED_UI_WIDTH * LVGL_BUF_LINES;
    lv_color_t *buf1 = heap_caps_malloc(buf_pixels * sizeof(lv_color_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    lv_color_t *buf2 = heap_caps_malloc(buf_pixels * sizeof(lv_color_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    assert(buf1 && buf2);
    lcd_init(buf1, LVGL_BUF_LINES);
    ESP_LOGI(TAG, "ST7789 135x240 ready");

    lv_init();
    static lv_disp_draw_buf_t draw_buf;
    lv_disp_draw_buf_init(&draw_buf, buf1, buf2, buf_pixels);
    lv_disp_drv_init(&s_disp_drv);
    s_disp_drv.draw_buf = &draw_buf;
    s_disp_drv.flush_cb = lvgl_flush;
    s_disp_drv.hor_res = LED_UI_WIDTH;
    s_disp_drv.ver_res = LED_UI_HEIGHT;
    lv_disp_drv_register(&s_disp_drv);

    const esp_timer_create_args_t tick_args = {.callback = lvgl_tick, .name = "lvgl_tick"};
    esp_timer_handle_t tick;
    ESP_ERROR_CHECK(esp_timer_create(&tick_args, &tick));
    ESP_ERROR_CHECK(esp_timer_start_periodic(tick, LVGL_TICK_MS * 1000));
}
