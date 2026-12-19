idf_component_register(
    SRCS "bme680.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_i2c
)