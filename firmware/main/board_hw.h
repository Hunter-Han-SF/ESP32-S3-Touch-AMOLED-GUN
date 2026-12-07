#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "exhibit_orbit.h"

typedef enum {
    BOARD_EV_BOOT_SHORT = 0,
    BOARD_EV_KEY_SHORT,
    BOARD_EV_KEY_LONG,
    BOARD_EV_PWR_SHORT,
} board_ev_t;

esp_err_t board_hw_start(void);
bool board_hw_poll_event(board_ev_t *ev);
void board_hw_get_imu(quat_t *out_q, bool *out_valid, uint32_t *out_samples);
void board_hw_set_sleep(bool asleep);
