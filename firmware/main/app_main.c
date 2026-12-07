#include "board_audio.h"
#include "board_display.h"
#include "board_hw.h"
#include "display_capture.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "nvs_flash.h"
#include "ui_app.h"

static const char *TAG = "gun_exhibit";

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_LOGI(TAG, "Booting gun_exhibit (PSRAM=%zu B)", esp_psram_get_size());

    ESP_ERROR_CHECK(board_display_start());
    ESP_ERROR_CHECK(board_hw_start());
    ESP_ERROR_CHECK(board_audio_start());
    ESP_ERROR_CHECK(ui_app_start());
    display_capture_start();

    ESP_LOGI(TAG, "All subsystems initialized");
}
