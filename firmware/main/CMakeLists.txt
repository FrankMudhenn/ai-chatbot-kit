idf_component_register(
    SRCS "main.c" "display.c" "font5x7.c" "audio.c" "buttons.c"
    INCLUDE_DIRS "."
    REQUIRES esp_lcd esp_driver_spi esp_driver_i2c esp_driver_gpio esp_driver_i2s esp_psram spi_flash
)
