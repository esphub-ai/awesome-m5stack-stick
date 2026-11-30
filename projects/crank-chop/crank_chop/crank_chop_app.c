// SPDX-License-Identifier: MIT
#include "esp_err.h"
#include "esp_log.h"
#include "board.h"
#include "chain_encoder.h"
#include "sfx.h"
#include "game.h"

static const char *TAG = "crank_chop";

void crank_chop_main(void)
{
    ESP_ERROR_CHECK(board_init());
    ESP_ERROR_CHECK(chain_encoder_init());
    if (sfx_init() != ESP_OK) {
        ESP_LOGW(TAG, "SFX init failed; continuing muted");
    }
    ESP_LOGI(TAG, "CRANK CHOP starting!");
    game_run();
}
