#include <string.h>
#include "oled.h"
#include "font5x7.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"



static esp_err_t oled_cmd(i2c_master_dev_handle_t dev, uint8_t cmd) {
    uint8_t buf[2];

    buf[0] = 0x00; // control byte for command
    buf[1] = cmd;
    return i2c_master_transmit(dev, buf, 2, 1000);
}

esp_err_t oled_flush(i2c_master_dev_handle_t dev, const uint8_t *fb) {
    esp_err_t err;
    for(size_t i = 0; i < 8; i++) {
        err = oled_cmd(dev, 0xB0 | i); // set page address
        if (err != ESP_OK) {
            return err;
        }
        err = oled_cmd(dev, 0x02); // set lower column address
        if (err != ESP_OK) {
            return err;
        }
        err = oled_cmd(dev, 0x10); // set higher column address
        if (err != ESP_OK) {
            return err;
        }
        uint8_t buf[1 + OLED_WIDTH];
        buf[0] = 0x40; // control byte for data
        memcpy(buf + 1, fb + i * OLED_WIDTH, OLED_WIDTH);
        err = i2c_master_transmit(dev, buf, sizeof(buf), 1000);
        if (err != ESP_OK) {
            return err;
        }
    }

    return ESP_OK;
}

static void oled_set_pixel(uint8_t *fb, int x, int y, bool on) {
    if (x < 0 || x >= OLED_WIDTH || y < 0 || y >= OLED_HEIGHT) {
        return; // out of bounds
    }
    
    int page = y / 8;
    int bit_index = y % 8;
    int byte_index = page * OLED_WIDTH + x;
    if (on) {
        fb[byte_index] |= (1 << bit_index);
    } else {
        fb[byte_index] &= ~(1 << bit_index);
    }
}

static void oled_draw_char(uint8_t *fb, int x, int y, char c) {
    if (c < FONT5X7_FIRST_CHAR || c > FONT5X7_LAST_CHAR) {
        return; // character not in font
    }
    const uint8_t *char_bitmap = font5x7[c - FONT5X7_FIRST_CHAR];
    for (int col = 0; col < FONT5X7_WIDTH; col++) {
        for (int row = 0; row < FONT5X7_HEIGHT; row++) {
            bool pixel_on = (char_bitmap[col] >> row) & 0x01;
            oled_set_pixel(fb, x + col, y + row, pixel_on);
        }
    }
}

void oled_draw_string(uint8_t *fb, int x, int y, const char * str) {
    while (*str) {
        oled_draw_char(fb, x, y, *str);
        x += FONT5X7_WIDTH + 1; // move to next character position
        str++;
    }
}

esp_err_t oled_init(i2c_master_dev_handle_t dev) {
    static const uint8_t oled_init_seq[] = {
        0xAE, // Display off
        0xD5, 0x80, // Set display clock divide ratio/oscillator frequency
        0xA8, 0x3F, // Set multiplex ratio (1 to 64)
        0xD3, 0x00, // Set display offset
        0x40, // Set start line address
        0x8D, 0x14, // Enable charge pump
        0xA1, // Set segment re-map to 0xA1
        0xC8, // Set COM output scan direction to remapped mode
        0xDA, 0x12, // Set COM pins hardware configuration
        0x81, 0xCF, // Set contrast control
        0xD9, 0xF1, // Set pre-charge period
        0xDB, 0x40, // Set VCOMH deselect level
        0xA4, // Disable entire display on
        0xA6, // Set normal display mode
        0xAF // Display on
    };

    for (size_t i = 0; i < sizeof(oled_init_seq); i++) {
        esp_err_t err = oled_cmd(dev, oled_init_seq[i]);
        if (err != ESP_OK) {
            ESP_LOGE("OLED", "init failed at byte %zu: %s", i, esp_err_to_name(err));
            return err;
        }
    }
    return ESP_OK;
}