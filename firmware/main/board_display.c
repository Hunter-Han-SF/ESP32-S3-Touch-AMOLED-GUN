#include "board_display.h"
#include <stdatomic.h>
#include <string.h>
#include "bsp/esp-bsp.h"
#include "bsp/touch.h"
#include "driver/spi_master.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_co5300.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "esp_memory_utils.h"

static const char *TAG = "board_display";

enum {
    STRIP_ROWS = 20,
    STRIP_BYTES = BSP_LCD_H_RES * STRIP_ROWS * (BSP_LCD_BITS_PER_PIXEL / 8),
};

static lv_indev_t *s_touch;
static lv_indev_read_cb_t s_bsp_read_touch;
static esp_lcd_panel_handle_t s_panel;
static int s_applied_brightness = -1;
static uint8_t *s_capture;
static size_t s_captured_bytes;
static bool s_raw_down, s_suppress_until_up;
static DRAM_ATTR _Atomic uint32_t s_screen_epoch = 1; /* Bit 0 = 1 means awake */
static atomic_uint s_touch_epoch;

uint32_t IRAM_ATTR board_screen_epoch(void) { return atomic_load(&s_screen_epoch); }
uint32_t board_touch_epoch(void) { return atomic_load(&s_touch_epoch); }
bool board_display_is_awake(void) { return (atomic_load(&s_screen_epoch) & 1u) != 0; }
lv_indev_t *board_display_get_touch(void) { return s_touch; }

static void read_touch(lv_indev_t *indev, lv_indev_data_t *data)
{
    s_bsp_read_touch(indev, data);
    s_raw_down = (data->state == LV_INDEV_STATE_PRESSED);
    bool was_busy = (board_touch_epoch() & 1u) != 0;
    bool busy = s_raw_down || lv_indev_get_scroll_obj(indev) != NULL;
    if (busy != was_busy) {
        atomic_fetch_add(&s_touch_epoch, 1);
    }
    if (!s_raw_down) {
        s_suppress_until_up = false;
    }
    if (!(board_screen_epoch() & 1u) || s_suppress_until_up) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    if (data->point.x >= BSP_LCD_H_RES) data->point.x = BSP_LCD_H_RES - 1;
    if (data->point.y >= BSP_LCD_V_RES) data->point.y = BSP_LCD_V_RES - 1;
    if (data->point.x < 0) data->point.x = 0;
    if (data->point.y < 0) data->point.y = 0;
}

static void round_panel_area(lv_area_t *area, void *ctx)
{
    (void)ctx;
    area->x1 &= ~1;
    area->y1 &= ~1;
    area->x2 |= 1;
    area->y2 |= 1;
}

static esp_err_t draw_dma_strip(lv_display_t *disp, esp_lcd_panel_handle_t handle,
                                int x1, int y1, int x2, int y2, const void *pixels, void *dma_strip)
{
    (void)disp;
    ESP_RETURN_ON_FALSE(x1 >= 0 && x1 < x2 && x2 <= BSP_LCD_H_RES &&
                        y1 >= 0 && y1 < y2 && y2 <= BSP_LCD_V_RES &&
                        ((x1 | y1 | x2 | y2) & 1) == 0, ESP_ERR_INVALID_ARG, TAG,
                        "Invalid LCD window (%d,%d)-(%d,%d)", x1, y1, x2, y2);
    size_t bytes = (size_t)(x2 - x1) * (y2 - y1) * sizeof(uint16_t);
    ESP_RETURN_ON_FALSE(pixels && bytes <= STRIP_BYTES && (bytes & 3U) == 0, ESP_ERR_INVALID_ARG,
                        TAG, "Invalid LCD strip %p (%zu B)", pixels, bytes);
    memcpy(dma_strip, pixels, bytes);
    esp_err_t err = esp_lcd_panel_draw_bitmap(handle, x1, y1, x2, y2, dma_strip);
    if (err == ESP_OK && s_capture) {
        const size_t row_bytes = (size_t)(x2 - x1) * 2;
        const uint8_t *src = pixels;
        for (int y = y1; y < y2; y++, src += row_bytes) {
            memcpy(s_capture + ((size_t)y * BSP_LCD_H_RES + x1) * 2, src, row_bytes);
        }
        s_captured_bytes += bytes;
    }
    return err;
}

esp_err_t board_display_capture(uint8_t *out, size_t size)
{
    const size_t frame_bytes = BSP_LCD_H_RES * BSP_LCD_V_RES * sizeof(uint16_t);
    if (!out || size != frame_bytes) return ESP_ERR_INVALID_SIZE;
    esp_err_t err = esp_lv_adapter_lock(1500);
    if (err != ESP_OK) return err;
    if (board_display_is_awake()) {
        s_captured_bytes = 0;
        s_capture = out;
        lv_obj_invalidate(lv_screen_active());
        lv_refr_now(lv_display_get_default());
        s_capture = NULL;
        err = s_captured_bytes == frame_bytes ? ESP_OK : ESP_ERR_INVALID_SIZE;
    } else {
        err = ESP_ERR_INVALID_STATE;
    }
    esp_lv_adapter_unlock();
    return err;
}

static esp_err_t set_brightness(uint8_t percent)
{
    if (!s_panel) return ESP_ERR_INVALID_STATE;
    if ((int)percent == s_applied_brightness) return ESP_OK;
    esp_err_t err = esp_lcd_panel_co5300_set_brightness(s_panel, percent);
    s_applied_brightness = (err == ESP_OK) ? (int)percent : -1;
    return err;
}

esp_err_t board_display_start(void)
{
    esp_lv_adapter_config_t adapter_cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    adapter_cfg.tick_period_ms = 10;
    adapter_cfg.task_stack_size = 12288;
    const bsp_display_config_t panel_cfg = {.max_transfer_sz = STRIP_BYTES};
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_touch_handle_t touch_hw = NULL;
    void *dma_strip = NULL;
    size_t spi_limit = 0;

    esp_err_t ret = esp_lv_adapter_init(&adapter_cfg);
    if (ret != ESP_OK) return ret;

    ESP_GOTO_ON_ERROR(bsp_display_new(&panel_cfg, &s_panel, &io), fail, TAG, "LCD panel init failed");
    ESP_GOTO_ON_ERROR(set_brightness(0), fail, TAG, "LCD brightness init failed");
    ESP_GOTO_ON_ERROR(spi_bus_get_max_transaction_len(BSP_LCD_SPI_NUM, &spi_limit), fail, TAG, "LCD SPI limit unavailable");
    ESP_GOTO_ON_FALSE(spi_limit >= STRIP_BYTES, ESP_ERR_INVALID_SIZE, fail, TAG, "LCD strip exceeds SPI limit");

    dma_strip = spi_bus_dma_memory_alloc(BSP_LCD_SPI_NUM, STRIP_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    ESP_GOTO_ON_FALSE(dma_strip, ESP_ERR_NO_MEM, fail, TAG, "Cannot allocate %d B LCD DMA staging", STRIP_BYTES);
    ESP_GOTO_ON_FALSE(esp_ptr_dma_capable(dma_strip) && ((uintptr_t)dma_strip & 3U) == 0,
                      ESP_ERR_INVALID_STATE, fail, TAG, "Invalid DMA staging addr %p", dma_strip);

    esp_lv_adapter_display_config_t disp_cfg = ESP_LV_ADAPTER_DISPLAY_SPI_WITH_PSRAM_DEFAULT_CONFIG(
        s_panel, io, BSP_LCD_H_RES, BSP_LCD_V_RES, ESP_LV_ADAPTER_ROTATE_0);
    disp_cfg.profile.buffer_height = STRIP_ROWS;
    lv_display_t *disp = esp_lv_adapter_register_display(&disp_cfg);
    ESP_GOTO_ON_FALSE(disp, ESP_ERR_NO_MEM, fail, TAG, "LCD display registration failed");
    ESP_GOTO_ON_ERROR(esp_lv_adapter_set_area_rounder_cb(disp, round_panel_area, NULL), fail, TAG, "LCD rounder setup failed");

    const esp_lv_adapter_draw_bitmap_callbacks_t draw = {.custom_draw_bitmap = draw_dma_strip};
    ESP_GOTO_ON_ERROR(esp_lv_adapter_set_draw_bitmap_callbacks(disp, &draw, dma_strip), fail, TAG, "LCD draw setup failed");

    const bsp_display_cfg_t touch_board_cfg = {.touch_flags = {.swap_xy = 1, .mirror_y = 1}};
    ESP_GOTO_ON_ERROR(bsp_touch_new(&touch_board_cfg, &touch_hw), fail, TAG, "Touch init failed");
    const esp_lv_adapter_touch_config_t touch_cfg = ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(disp, touch_hw);
    s_touch = esp_lv_adapter_register_touch(&touch_cfg);
    ESP_GOTO_ON_FALSE(s_touch, ESP_ERR_NO_MEM, fail, TAG, "Touch registration failed");

    ESP_GOTO_ON_ERROR(esp_lv_adapter_start(), fail, TAG, "LVGL task startup failed");

    if (esp_lv_adapter_lock(1000) == ESP_OK) {
        s_bsp_read_touch = lv_indev_get_read_cb(s_touch);
        if (s_bsp_read_touch) {
            lv_indev_set_read_cb(s_touch, read_touch);
        }
        esp_lv_adapter_unlock();
    }

    ESP_LOGI(TAG, "CO5300 480x480 + CST9220 ready (PSRAM buffers, %d-row internal DMA strip, largest DMA block %zu B)",
             STRIP_ROWS, heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    return ESP_OK;

fail:
    esp_lv_adapter_deinit();
    s_touch = NULL;
    s_panel = NULL;
    s_applied_brightness = -1;
    heap_caps_free(dma_strip);
    return ret;
}

void board_display_set_power(bool on, uint8_t brightness)
{
    bool awake = board_display_is_awake();
    if (on != awake) {
        if (s_touch) {
            s_suppress_until_up = true;
            lv_indev_reset(s_touch, NULL);
        }
        if (s_panel) {
            esp_err_t err = esp_lcd_panel_disp_on_off(s_panel, on);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "Panel power(%d): %s", on, esp_err_to_name(err));
            }
        }
        s_applied_brightness = -1;
        atomic_fetch_add(&s_screen_epoch, 1);
        if (on) {
            lv_obj_invalidate(lv_screen_active());
        }
    }
    esp_err_t err = set_brightness(on ? (brightness > 100 ? 100 : brightness) : 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Panel brightness: %s", esp_err_to_name(err));
    }
}
