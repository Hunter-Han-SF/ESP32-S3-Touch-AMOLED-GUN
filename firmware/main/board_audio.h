#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "exhibit_state.h"

esp_err_t board_audio_start(void);
/* shown_model is the catalog index of the model on screen, as in web/src/audio.ts. */
void board_audio_play(exhibit_cue_t cue, uint8_t shown_model);
void board_audio_stop(void);
void board_audio_set_muted(bool muted);
