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

/*
 * Copy of what the panel currently shows, one flag per page. A page whose bytes did not change since the
 * last successful flush is skipped, so a mostly static screen costs a fraction of a full flush.
 */
static uint8_t shown[OLED_FB_SIZE];
static bool shown_valid[OLED_HEIGHT / 8];

esp_err_t oled_flush(i2c_master_dev_handle_t dev, const uint8_t *fb) {
    for (size_t page = 0; page < OLED_HEIGHT / 8; page++) {
        const uint8_t *src = fb + page * OLED_WIDTH;
        if (shown_valid[page] && memcmp(shown + page * OLED_WIDTH, src, OLED_WIDTH) == 0) {
            continue;
        }

        // control byte 0x00 = everything after it is a command: set page, set column (SH1106 starts at 2)
        uint8_t cmds[4] = {0x00, (uint8_t)(0xB0 | page), 0x02, 0x10};
        esp_err_t err = i2c_master_transmit(dev, cmds, sizeof(cmds), 1000);
        if (err != ESP_OK) {
            shown_valid[page] = false;
            return err;
        }

        uint8_t buf[1 + OLED_WIDTH];
        buf[0] = 0x40; // control byte for data
        memcpy(buf + 1, src, OLED_WIDTH);
        err = i2c_master_transmit(dev, buf, sizeof(buf), 1000);
        if (err != ESP_OK) {
            shown_valid[page] = false;
            return err;
        }
        memcpy(shown + page * OLED_WIDTH, src, OLED_WIDTH);
        shown_valid[page] = true;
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

esp_err_t oled_set_contrast(i2c_master_dev_handle_t dev, uint8_t contrast) {
    esp_err_t err = oled_cmd(dev, 0x81);   /* set contrast control */
    if (err != ESP_OK) {
        return err;
    }
    return oled_cmd(dev, contrast);
}

esp_err_t oled_set_power(i2c_master_dev_handle_t dev, bool on) {
    return oled_cmd(dev, on ? 0xAF : 0xAE);
}

esp_err_t oled_init(i2c_master_dev_handle_t dev) {
    memset(shown_valid, 0, sizeof(shown_valid));   /* the panel contents are unknown after (re)init */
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