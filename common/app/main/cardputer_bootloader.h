// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "eh_agent_ext.h"

#if defined(BOARD_ID) && BOARD_ID == 24
#include "esp_ota_ops.h"
#include "esp_system.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#if defined(BOARD_ID) && BOARD_ID == 24
/* M5Stack Cardputer-Adv (BOARD_ID == 24):
 * Keyboard controller is TCA8418 on internal I2C (SDA=GPIO8, SCL=GPIO9, addr=0x34).
 * Top-left Esc / '`' key is physical matrix (R0, C0) -> logical (row=0, col=0).
 *
 * Uses minimal open-drain GPIO bit-bang I2C (~100 kHz) instead of ESP-IDF's
 * legacy driver/i2c.h or driver/i2c_master.h so projects using either I2C
 * driver stack never hit a driver_ng/legacy runtime conflict.
 */
#define CP_I2C_SDA GPIO_NUM_8
#define CP_I2C_SCL GPIO_NUM_9
#define CP_TCA8418_ADDR 0x34
#define CP_TCA_ROW_STATUS 0x14
#define CP_TCA_COL_OUTPUT 0x18
#define CP_TCA_ROW_KEYPAD 0x1D
#define CP_TCA_COL_KEYPAD 0x1E
#define CP_TCA_ROW_DIRECTION 0x23
#define CP_TCA_COL_DIRECTION 0x24
#define CP_TCA_ROW_DEBOUNCE_DISABLE 0x29
#define CP_TCA_ROW_PULL_DISABLE 0x2C
#define CP_TCA_ESC_BIT 0x01

static inline void cp_i2c_delay(void) {
    esp_rom_delay_us(5);
}

static inline void cp_i2c_start(void) {
    gpio_set_level(CP_I2C_SDA, 1);
    gpio_set_level(CP_I2C_SCL, 1);
    cp_i2c_delay();
    gpio_set_level(CP_I2C_SDA, 0);
    cp_i2c_delay();
    gpio_set_level(CP_I2C_SCL, 0);
    cp_i2c_delay();
}

static inline void cp_i2c_stop(void) {
    gpio_set_level(CP_I2C_SDA, 0);
    cp_i2c_delay();
    gpio_set_level(CP_I2C_SCL, 1);
    cp_i2c_delay();
    gpio_set_level(CP_I2C_SDA, 1);
    cp_i2c_delay();
}

static inline bool cp_i2c_write_byte(uint8_t byte) {
    for (int i = 7; i >= 0; --i) {
        gpio_set_level(CP_I2C_SDA, (byte >> i) & 1);
        cp_i2c_delay();
        gpio_set_level(CP_I2C_SCL, 1);
        cp_i2c_delay();
        gpio_set_level(CP_I2C_SCL, 0);
        cp_i2c_delay();
    }
    gpio_set_level(CP_I2C_SDA, 1);  // release SDA for ACK
    cp_i2c_delay();
    gpio_set_level(CP_I2C_SCL, 1);
    cp_i2c_delay();
    bool ack = (gpio_get_level(CP_I2C_SDA) == 0);
    gpio_set_level(CP_I2C_SCL, 0);
    cp_i2c_delay();
    return ack;
}

static inline uint8_t cp_i2c_read_byte(bool send_ack) {
    uint8_t val = 0;
    gpio_set_level(CP_I2C_SDA, 1);
    for (int i = 7; i >= 0; --i) {
        cp_i2c_delay();
        gpio_set_level(CP_I2C_SCL, 1);
        cp_i2c_delay();
        if (gpio_get_level(CP_I2C_SDA)) {
            val |= (uint8_t)(1U << i);
        }
        gpio_set_level(CP_I2C_SCL, 0);
    }
    gpio_set_level(CP_I2C_SDA, send_ack ? 0 : 1);
    cp_i2c_delay();
    gpio_set_level(CP_I2C_SCL, 1);
    cp_i2c_delay();
    gpio_set_level(CP_I2C_SCL, 0);
    gpio_set_level(CP_I2C_SDA, 1);
    cp_i2c_delay();
    return val;
}

static inline bool cp_tca_write_reg(uint8_t reg, uint8_t val) {
    cp_i2c_start();
    bool ok = cp_i2c_write_byte((uint8_t)(CP_TCA8418_ADDR << 1)) &&
              cp_i2c_write_byte(reg) &&
              cp_i2c_write_byte(val);
    cp_i2c_stop();
    return ok;
}

static inline bool cp_tca_read_reg(uint8_t reg, uint8_t *out) {
    cp_i2c_start();
    bool ok = cp_i2c_write_byte((uint8_t)(CP_TCA8418_ADDR << 1)) &&
              cp_i2c_write_byte(reg);
    if (!ok) {
        cp_i2c_stop();
        return false;
    }
    cp_i2c_start();
    ok = cp_i2c_write_byte((uint8_t)((CP_TCA8418_ADDR << 1) | 1));
    if (ok) {
        *out = cp_i2c_read_byte(false);
    }
    cp_i2c_stop();
    return ok;
}

static inline bool cp_adv_is_esc_held(void) {
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << CP_I2C_SDA) | (1ULL << CP_I2C_SCL),
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&io) != ESP_OK) {
        return false;
    }
    gpio_set_level(CP_I2C_SDA, 1);
    gpio_set_level(CP_I2C_SCL, 1);
    esp_rom_delay_us(20);

    /* Recover I2C bus in case RST occurred mid-transaction while TCA8418 held SDA low. */
    if (gpio_get_level(CP_I2C_SDA) == 0) {
        for (int i = 0; i < 9 && gpio_get_level(CP_I2C_SDA) == 0; ++i) {
            gpio_set_level(CP_I2C_SCL, 0);
            cp_i2c_delay();
            gpio_set_level(CP_I2C_SCL, 1);
            cp_i2c_delay();
        }
        cp_i2c_stop();
    }

    /* Follow the controller's keypad direction: drive only C0 low and
     * read R0 with its pull-up enabled. With GPIO debounce enabled, TI's
     * GPIO_DAT_STAT can return the default value until it sees an edge. */
    struct {
        uint8_t reg;
        uint8_t scan_value;
        uint8_t saved_value;
    } scan[] = {
        { CP_TCA_ROW_KEYPAD, 0, 0 },
        { CP_TCA_COL_KEYPAD, 0, 0 },
        { CP_TCA_ROW_DIRECTION, 0, 0 },
        { CP_TCA_ROW_PULL_DISABLE, 0, 0 },
        { CP_TCA_ROW_DEBOUNCE_DISABLE, CP_TCA_ESC_BIT, 0 },
        { CP_TCA_COL_OUTPUT, 0, 0 },
        { CP_TCA_COL_DIRECTION, CP_TCA_ESC_BIT, 0 },
    };
    const unsigned count = sizeof(scan) / sizeof(scan[0]);
    unsigned restore_count = 0;
    bool ok = true;
    for (unsigned i = 0; i < count; ++i) {
        if (!cp_tca_read_reg(scan[i].reg, &scan[i].saved_value)) {
            ok = false;
            break;
        }
        ++restore_count;
        if (!cp_tca_write_reg(scan[i].reg, scan[i].scan_value)) {
            ok = false;
            break;
        }
    }

    uint8_t rows = 0xFF;
    bool held = false;
    if (ok) {
        esp_rom_delay_us(50);
        ok = cp_tca_read_reg(CP_TCA_ROW_STATUS, &rows);
        held = ok && !(rows & CP_TCA_ESC_BIT);
    }

    /* Only wait for software debounce if the key is already down. */
    for (int i = 0; held && i < 5; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
        ok = cp_tca_read_reg(CP_TCA_ROW_STATUS, &rows);
        held = ok && !(rows & CP_TCA_ESC_BIT);
    }

    while (restore_count > 0) {
        --restore_count;
        if (!cp_tca_write_reg(scan[restore_count].reg, scan[restore_count].saved_value)) {
            ok = false;
        }
    }
    gpio_reset_pin(CP_I2C_SDA);
    gpio_reset_pin(CP_I2C_SCL);
    if (!ok) {
        ESP_LOGW("cardputer_boot", "TCA8418 Esc scan failed");
    }
    return ok && held;
}

static inline esp_err_t cp_adv_enter_launcher(void) {
    const char *tag = "cardputer_boot";
    char saved[17] = {};
    esp_err_t read = eh_nvs_get_str(EH_KEY_LSLOT, saved, sizeof(saved));
    bool prefer_b = read == ESP_OK && strcmp(saved, "launcher_b") == 0;
    ESP_LOGI(tag, "Launcher slot record: %s",
             read == ESP_OK && (prefer_b || strcmp(saved, "launcher_a") == 0)
                 ? saved : esp_err_to_name(read == ESP_OK ? ESP_ERR_INVALID_STATE : read));

    esp_err_t err = eh_nvs_set_u8(EH_KEY_HOLD, 1);
    if (err != ESP_OK) {
        ESP_LOGE(tag, "Cannot set launcher hold flag: %s", esp_err_to_name(err));
        return err;
    }
    for (unsigned i = 0; i < 2; ++i) {
        bool use_b = (i == 0) == prefer_b;
        const char *label = use_b ? "launcher_b" : "launcher_a";
        const esp_partition_t *slot = esp_partition_find_first(
            ESP_PARTITION_TYPE_APP, use_b ? ESP_PARTITION_SUBTYPE_APP_OTA_1 : ESP_PARTITION_SUBTYPE_APP_OTA_0, label);
        if (!slot) {
            ESP_LOGW(tag, "Launcher partition %s not found", label);
            err = ESP_ERR_NOT_FOUND;
            continue;
        }
        err = esp_ota_set_boot_partition(slot);
        if (err == ESP_OK) {
            ESP_LOGI(tag, "Selected %s at 0x%lx; restarting", label, (unsigned long)slot->address);
            vTaskDelay(pdMS_TO_TICKS(200));
            esp_restart();
        }
        ESP_LOGW(tag, "Cannot boot %s: %s", label, esp_err_to_name(err));
        if (err != ESP_ERR_OTA_VALIDATE_FAILED) {
            break;
        }
    }
    esp_err_t clear = eh_nvs_erase(EH_KEY_HOLD);
    if (clear != ESP_OK) {
        ESP_LOGW(tag, "Cannot clear launcher hold flag: %s", esp_err_to_name(clear));
    }
    return err;
}
#endif

#if defined(BOARD_ID) && BOARD_ID == 14
/* M5Stack Cardputer v1.1 (BOARD_ID == 14):
 * 74HC138 address lines: GPIO 8 (bit0), GPIO 9 (bit1), GPIO 11 (bit2).
 * Input columns: {13, 15, 3, 4, 5, 6, 7}.
 * Top-left Esc / '`' key is (i=7 -> 8=1, 9=1, 11=1; j=0 -> GPIO 13 active-low).
 */
static inline bool cp_v1_is_esc_held(void) {
    const gpio_config_t out_cfg = {
        .pin_bit_mask = (1ULL << GPIO_NUM_8) | (1ULL << GPIO_NUM_9) | (1ULL << GPIO_NUM_11),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    const gpio_config_t in_cfg = {
        .pin_bit_mask = (1ULL << GPIO_NUM_13),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&out_cfg) != ESP_OK || gpio_config(&in_cfg) != ESP_OK) {
        return false;
    }

    gpio_set_level(GPIO_NUM_8, 1);
    gpio_set_level(GPIO_NUM_9, 1);
    gpio_set_level(GPIO_NUM_11, 1);
    esp_rom_delay_us(20);

    bool held = (gpio_get_level(GPIO_NUM_13) == 0);
    if (held) {
        for (int i = 0; i < 5; ++i) {
            vTaskDelay(pdMS_TO_TICKS(10));
            if (gpio_get_level(GPIO_NUM_13) != 0) {
                held = false;
                break;
            }
        }
    }

    gpio_reset_pin(GPIO_NUM_8);
    gpio_reset_pin(GPIO_NUM_9);
    gpio_reset_pin(GPIO_NUM_11);
    gpio_reset_pin(GPIO_NUM_13);
    return held;
}
#endif

/* Check the physical EspHub Bootloader recovery key at boot.
 * - Both Cardputer (BOARD_ID == 14) and Cardputer-Adv (BOARD_ID == 24):
 *   hold the top-left Esc ('`' / '~') key while powering on or pressing RST.
 * - Normal boots skip the software debounce delay.
 * - If held for ~50 ms, initializes NVS and calls eh_enter_bootloader()
 *   to reboot straight into EspHub Bootloader mode (distinct from holding G0,
 *   which enters ESP32-S3 hardware ROM download mode).
 */
static inline void cardputer_check_bootloader_button(void) {
    bool held = false;
#if defined(BOARD_ID) && BOARD_ID == 24
    held = cp_adv_is_esc_held();
#elif defined(BOARD_ID) && BOARD_ID == 14
    held = cp_v1_is_esc_held();
#else
    return;
#endif

    if (!held) {
        return;
    }

    ESP_LOGW("cardputer_boot", "Bootloader key (Esc/'`') held at boot; entering EspHub bootloader");
    esp_err_t err = eh_nvs_init();
    if (err != ESP_OK) {
        ESP_LOGE("cardputer_boot", "eh_nvs_init failed: %s", esp_err_to_name(err));
        return;
    }
#if defined(BOARD_ID) && BOARD_ID == 24
    err = cp_adv_enter_launcher();
#else
    err = eh_enter_bootloader();
#endif
    if (err != ESP_OK) {
        ESP_LOGE("cardputer_boot", "Launcher switch failed: %s", esp_err_to_name(err));
    }
}

#ifdef __cplusplus
}
#endif
