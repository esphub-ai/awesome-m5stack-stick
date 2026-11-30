#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t chain_encoder_init(void);

bool chain_encoder_is_connected(void);

/* Consumes and returns accumulated signed rotary ticks since last call. */
int32_t chain_encoder_take_delta(void);

/* Consumes and returns true if center button was clicked since last call. */
bool chain_encoder_take_click(void);

/* Sets Chain Encoder RGB LED color (applied asynchronously by polling task). */
void chain_encoder_set_rgb(uint8_t r, uint8_t g, uint8_t b);

#ifdef __cplusplus
}
#endif
