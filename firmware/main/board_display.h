#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "lvgl.h"

esp_err_t board_display_start(void);
void board_display_set_power(bool on, uint8_t brightness);
bool board_display_is_awake(void);
uint32_t board_screen_epoch(void);
uint32_t board_touch_epoch(void);
lv_indev_t *board_display_get_touch(void);
/* Repaint once and capture the packed RGB565 bytes submitted to the panel. */
esp_err_t board_display_capture(uint8_t *out, size_t size);
