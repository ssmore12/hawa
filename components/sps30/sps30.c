#include "sps30.h"
#include <stdbool.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sensirion_common.h"

#define SPS30_CMD_START_MEASUREMENT 0x0010
#define SPS30_CMD_STOP_MEASUREMENT  0x0104
#define SPS30_CMD_DATA_READY        0x0202
#define SPS30_CMD_START_FAN_CLEAN   0x5607
#define SPS30_CMD_READ_MEASUREMENT  0x0300
#define SPS30_CMD_READ_SERIAL  0xD033
#define SPS30_CMD_READ_VERSION 0xD100

#define SPS30_I2C_TIMEOUT_MS 1000
#define SPS30_MAX_WORDS 20          /* longest reply: the 10 measured floats, 20 words */
#define SPS30_OUTPUT_FORMAT_FLOAT 0x03

/*
 * The SPS30 wire format: every command is a 16-bit pointer (MSB first). A reply is a
 * sequence of 16-bit words, each followed by one CRC byte, i.e. 3 bytes per word.
 * This helper sends the pointer, waits, reads `n_words` words and checks every CRC.
 * The raw 16-bit words go (without CRC bytes) into `out`, MSB first, 2 bytes per word.
 */
static esp_err_t sps30_read_words(i2c_master_dev_handle_t dev, uint16_t cmd,
                                  uint8_t *out, size_t n_words) {
    if (n_words == 0 || n_words > SPS30_MAX_WORDS) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t cmd_buf[2] = {(uint8_t)(cmd >> 8), (uint8_t)(cmd & 0xFF)};
    esp_err_t err = i2c_master_transmit(dev, cmd_buf, sizeof(cmd_buf), SPS30_I2C_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(20));   /* datasheet: pointer-set to read takes a few ms */

    uint8_t raw[SPS30_MAX_WORDS * 3];
    err = i2c_master_receive(dev, raw, n_words * 3, SPS30_I2C_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }

    for (size_t i = 0; i < n_words; i++) {
        const uint8_t *w = &raw[i * 3];
        if (sensirion_crc8(w, 2) != w[2]) {
            return ESP_ERR_INVALID_CRC;
        }
        out[i * 2] = w[0];
        out[i * 2 + 1] = w[1];
    }
    return ESP_OK;
}

esp_err_t sps30_read_version(i2c_master_dev_handle_t dev, uint8_t *major, uint8_t *minor) {
    uint8_t w[2];
    esp_err_t err = sps30_read_words(dev, SPS30_CMD_READ_VERSION, w, 1);
    if (err != ESP_OK) {
        return err;
    }
    *major = w[0];
    *minor = w[1];
    return ESP_OK;
}

esp_err_t sps30_read_serial(i2c_master_dev_handle_t dev, char *buf, size_t buf_len) {
    if (buf_len < 33) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t w[32];
    esp_err_t err = sps30_read_words(dev, SPS30_CMD_READ_SERIAL, w, 16);
    if (err != ESP_OK) {
        return err;
    }
    memcpy(buf, w, 32);
    buf[32] = '\0';    /* the sensor already ends the string with 0x00; this guards the full-length case */
    return ESP_OK;
}

/* Send a command with no arguments (e.g. stop measurement). */
static esp_err_t sps30_write_cmd(i2c_master_dev_handle_t dev, uint16_t cmd) {
    uint8_t buf[2] = {(uint8_t)(cmd >> 8), (uint8_t)(cmd & 0xFF)};
    esp_err_t err = i2c_master_transmit(dev, buf, sizeof(buf), SPS30_I2C_TIMEOUT_MS);
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return err;
}

esp_err_t sps30_start_measurement(i2c_master_dev_handle_t dev) {
    /* pointer (2 bytes) + one argument word {format, 0x00} + its CRC */
    uint8_t arg[2] = {SPS30_OUTPUT_FORMAT_FLOAT, 0x00};
    uint8_t buf[5] = {
        (uint8_t)(SPS30_CMD_START_MEASUREMENT >> 8), (uint8_t)(SPS30_CMD_START_MEASUREMENT & 0xFF),
        arg[0], arg[1], sensirion_crc8(arg, 2),
    };
    esp_err_t err = i2c_master_transmit(dev, buf, sizeof(buf), SPS30_I2C_TIMEOUT_MS);
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return err;
}

esp_err_t sps30_stop_measurement(i2c_master_dev_handle_t dev) {
    return sps30_write_cmd(dev, SPS30_CMD_STOP_MEASUREMENT);
}

esp_err_t sps30_data_ready(i2c_master_dev_handle_t dev, bool *ready) {
    uint8_t w[2];
    esp_err_t err = sps30_read_words(dev, SPS30_CMD_DATA_READY, w, 1);
    if (err != ESP_OK) {
        return err;
    }
    *ready = (w[1] == 0x01);    /* the flag is the low byte of the word */
    return ESP_OK;
}

/* The sensor sends IEEE-754 floats MSB first (big endian); the ESP32 is little endian. */
static float sps30_float_from_be(const uint8_t *b) {
    uint32_t u = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

esp_err_t sps30_read_measurement(i2c_master_dev_handle_t dev, sps30_data_t *out) {
    uint8_t w[40];
    esp_err_t err = sps30_read_words(dev, SPS30_CMD_READ_MEASUREMENT, w, 20);
    if (err != ESP_OK) {
        return err;
    }
    float *dst = (float *)out;     /* sps30_data_t is 10 floats in wire order */
    for (int i = 0; i < 10; i++) {
        dst[i] = sps30_float_from_be(&w[i * 4]);
    }
    return ESP_OK;
}

esp_err_t sps30_start_fan_cleaning(i2c_master_dev_handle_t dev) {
    return sps30_write_cmd(dev, SPS30_CMD_START_FAN_CLEAN);
}
