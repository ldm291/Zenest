if(DEFINED ENV{IDF_COMPONENT_MANAGER} AND "$ENV{IDF_COMPONENT_MANAGER}" STREQUAL "0")
    set(LOCAL_BSP_REQ espressif__esp_codec_dev espressif__esp_lvgl_adapter lvgl__lvgl)
endif()
idf_component_register(
    SRCS "esp32_s3_touch_lcd_1_54.c"
    INCLUDE_DIRS "include" "include/bsp"
    PRIV_INCLUDE_DIRS "priv_include"
    REQUIRES esp_driver_gpio esp_driver_i2c esp_driver_i2s esp_driver_sdmmc esp_lcd ${LOCAL_BSP_REQ}
    PRIV_REQUIRES esp_driver_ledc esp_driver_spi esp_timer esp_psram fatfs sdmmc
)
