idf_component_register(
    SRCS "app_main.c"
         "assets_audio.c"
         "board_audio.c"
         "board_display.c"
         "board_hw.c"
         "display_capture.c"
         "exhibit_orbit.c"
         "exhibit_state.c"
         "renderer3d.c"
         "ui_app.c"
         "ui_fonts.c"
    INCLUDE_DIRS "."
    EMBED_FILES "exterior_views.bin"
    PRIV_REQUIRES nvs_flash esp_timer esp_driver_gpio esp_driver_i2c esp_driver_spi esp_driver_i2s
                  esp_lcd espressif__esp_lcd_touch espressif__esp_lcd_co5300 espressif__esp_codec_dev esp_psram
                  espressif__esp_new_jpeg espressif__zlib
)
