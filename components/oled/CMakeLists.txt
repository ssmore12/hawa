idf_component_register(
    SRCS "oled.c" "oled_gfx.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_i2c
)
