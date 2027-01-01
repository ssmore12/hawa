#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

#define OLED_I2C_ADDRESS 0x3C
#define OLED_WIDTH 128
#define OLED_HEIGHT 64
#define OLED_FB_SIZE (OLED_WIDTH * OLED_HEIGHT / 8)

esp_err_t oled_init(i2c_master_dev_handle_t dev);
esp_err_t oled_flush(i2c_master_dev_handle_t dev, const uint8_t *fb);
void oled_draw_string(uint8_t *fb, int x, int y, const char * str);

/* Contrast 0..255 (maps to the panel brightness). */
esp_err_t oled_set_contrast(i2c_master_dev_handle_t dev, uint8_t contrast);

/* Turn the panel on or off. Off is fully dark and low power; the picture memory and settings are kept. */
esp_err_t oled_set_power(i2c_master_dev_handle_t dev, bool on);
