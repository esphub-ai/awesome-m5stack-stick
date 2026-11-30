#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SFX_CHOP = 0,
    SFX_GOLD,
    SFX_FEVER,
    SFX_CLANG,
    SFX_FINISH,
} sfx_kind_t;

esp_err_t sfx_init(void);
void sfx_play(sfx_kind_t kind, uint8_t pitch_step);

#ifdef __cplusplus
}
#endif
