#include <stdio.h>
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "font5x7.h"

static const uint8_t SCD41_CMD_START_PERIODIC[] = {0x21, 0xB1};
static const uint8_t SCD41_CMD_STOP_PERIODIC[]  = {0x3F, 0x86};
static const uint8_t SCD41_CMD_READY_STATUS[]  = {0xE4, 0xB8};
static const uint8_t SCD41_CMD_READ_MEASUREMENT[]  = {0xEC, 0x05};


#define CRC8_POLYNOMIAL 0x31
#define CRC8_INIT 0xff

#define SCD41_I2C_ADDRESS 0x62
#define OLED_I2C_ADDRESS 0x3C
#define BME280_I2C_ADDRESS 0x77

#define OLED_WIDTH 128
#define OLED_HEIGHT 64

typedef struct {
    const char *name;
    uint8_t addr;
    bool required;
} i2c_expected_t;

static const i2c_expected_t expected[] = {
    {"SCD41", SCD41_I2C_ADDRESS, true},
    {"OLED", OLED_I2C_ADDRESS, true},
    {"BME280", BME280_I2C_ADDRESS, false},
};

// Function to check if expected devices are present on the I2C bus
static int i2c_check_devices(i2c_master_bus_handle_t bus) {
    int missing_required = 0;
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        esp_err_t err = i2c_master_probe(bus, expected[i].addr, 50);
        if (err == ESP_OK) {
            ESP_LOGI("I2C", "%s (0x%02X): OK", expected[i].name, expected[i].addr);
        } else {
            ESP_LOGE("I2C", "%s (0x%02X): NOT FOUND (%s)%s",
                     expected[i].name, expected[i].addr, esp_err_to_name(err),
                     expected[i].required ? "" : " [optional]");
            if (expected[i].required) {
                missing_required++;
            }
        }
    }
    return missing_required;
}

uint8_t sensirion_common_generate_crc(const uint8_t* data, uint16_t count) {
    uint16_t current_byte;
    uint8_t crc = CRC8_INIT;
    uint8_t crc_bit;
    /* calculates 8-Bit checksum with given polynomial */
    for (current_byte = 0; current_byte < count; ++current_byte) {
        crc ^= (data[current_byte]);
        for (crc_bit = 8; crc_bit > 0; --crc_bit) {
            if (crc & 0x80)
                crc = (crc << 1) ^ CRC8_POLYNOMIAL;
            else
                crc = (crc << 1);
        }
    }
    return crc;
}

esp_err_t scd41_parse_word(const uint8_t *buf, uint16_t *out) {
    // check crc
    uint8_t crc = sensirion_common_generate_crc(buf, 2);
    if (crc != buf[2]) {
        return ESP_ERR_INVALID_CRC;
    }
    *out = (buf[0] << 8) | buf[1];
    return ESP_OK;

}

esp_err_t scd41_data_ready(i2c_master_dev_handle_t dev, bool *ready) {
    esp_err_t err;

    // wait 10ms and check if the sensor is ready
    err = i2c_master_transmit(dev, SCD41_CMD_READY_STATUS, 2, 1000);
    if (err != ESP_OK) {
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(10));

    // read 3 bytes of data (2 bytes + 1 byte CRC)
    uint8_t buf[3];
    err = i2c_master_receive(dev, buf, 3, 1000);
    if (err != ESP_OK) {
        return err;
    }

    uint16_t word;
    err = scd41_parse_word(buf, &word);
    if (err != ESP_OK) {
        return err;
    }

    *ready = (word & 0x07FF) != 0;
    
    return ESP_OK;
}

esp_err_t scd41_read_measurement(i2c_master_dev_handle_t dev, uint16_t *co2_raw, uint16_t *temp_raw, uint16_t *rh_raw) {
    esp_err_t err;
    
    // read 6 bytes of data (2 bytes + 1 byte CRC) * 3
    err = i2c_master_transmit(dev, SCD41_CMD_READ_MEASUREMENT, 2, 1000);
    if (err != ESP_OK) {
        return err;
    }

    vTaskDelay(pdMS_TO_TICKS(10));

    // read 9 bytes of data (2 bytes + 1 byte CRC) * 3
    uint8_t buf[9];
    err = i2c_master_receive(dev, buf, 9, 1000);
    if (err != ESP_OK) {
        return err;
    }

    // parse the 3 words
    err = scd41_parse_word(buf, co2_raw);
    if (err != ESP_OK) {
        return err;
    }
    err = scd41_parse_word(buf + 3, temp_raw);
    if (err != ESP_OK) {
        return err;
    }
    err = scd41_parse_word(buf + 6, rh_raw);
    if (err != ESP_OK) {
        return err;
    }

    return ESP_OK;
}

// Convert raw temperature to Celsius
float scd41_temp_c(uint16_t temp_raw) {
    return -45 + 175 * (temp_raw / 65535.0);
}

// Convert Celsius to Fahrenheit
float scd41_temp_f(float temp_c) {
    return (temp_c * 9 / 5) + 32;
}

// Convert raw humidity to percentage
float scd41_rh_percent(uint16_t rh_raw) {
    return 100 * (rh_raw / 65535.0);
}

const char *co2_quality(uint16_t ppm) {
    if (ppm < 400) {
        return "Great";
    } else if (ppm < 800) {
        return "Good";
    } else if (ppm < 1200) {
        return "Fair";
    } else {
        return "Poor";
    } 
}


esp_err_t oled_cmd(i2c_master_dev_handle_t dev, uint8_t cmd) {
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

void oled_set_pixel(uint8_t *fb, int x, int y, bool on) {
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

void oled_draw_char(uint8_t *fb, int x, int y, char c) {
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

static esp_err_t scd41_restart(i2c_master_dev_handle_t scd_device) {
    // first stop any ongoing periodic measurement and wait 500ms
    ESP_LOGI("SCD41", "Stopping any ongoing periodic measurement...");
    esp_err_t err = i2c_master_transmit(scd_device, SCD41_CMD_STOP_PERIODIC, 2, 1000);
    if (err != ESP_OK) {
        return err;
    }

    ESP_LOGI("SCD41", "Waiting 500ms for sensor to stop periodic measurement...");
    vTaskDelay(pdMS_TO_TICKS(500));

    // then start periodic measurement
    ESP_LOGI("SCD41", "Starting periodic measurement...");
    return i2c_master_transmit(scd_device, SCD41_CMD_START_PERIODIC, 2, 1000);
}

void app_main(void) {
    uint8_t test[] = {0xBE, 0xEF};
    assert(sensirion_common_generate_crc(test, 2) == 0x92);
    uint8_t good[] = {0xBE, 0xEF, 0x92};
    uint16_t v;
    assert(scd41_parse_word(good, &v) == ESP_OK && v == 0xBEEF);
    uint8_t bad[] = {0xBE, 0xEF, 0x00};
    assert(scd41_parse_word(bad, &v) == ESP_ERR_INVALID_CRC);
    
    i2c_master_bus_config_t bus_config = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = GPIO_NUM_4,
        .scl_io_num = GPIO_NUM_5,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags = {
            .enable_internal_pullup = true
        }
    };
    
    i2c_master_bus_handle_t bus;

    ESP_LOGI("SCD41", "Creating I2C bus...");
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_config, &bus));

    int missing = i2c_check_devices(bus);
    if (missing > 0) {
        ESP_LOGE("I2C", "%d required device(s) missing, check wiring", missing);
    }
    
    // add the SCD41 device to the I2C bus
    i2c_device_config_t scd_device_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = SCD41_I2C_ADDRESS,
        .scl_speed_hz = 100000
    };
    i2c_master_dev_handle_t scd_device;
    ESP_LOGI("SCD41", "Adding SCD41 device to I2C bus...");
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &scd_device_config, &scd_device));

        

    // add the OLED device to the I2C bus
    i2c_device_config_t oled_device_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = OLED_I2C_ADDRESS,
        .scl_speed_hz = 100000
    };
    i2c_master_dev_handle_t oled_device;
    ESP_LOGI("OLED", "Adding OLED device to I2C bus...");
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &oled_device_config, &oled_device));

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

    
    bool oled_ok = true;
    for (size_t i = 0; i < sizeof(oled_init_seq); i++) {
        esp_err_t err = oled_cmd(oled_device, oled_init_seq[i]);
        if (err != ESP_OK) {
            ESP_LOGE("OLED", "init failed at byte %zu: %s", i, esp_err_to_name(err));
            oled_ok = false;
            break;
        }
    }

    uint8_t fb[OLED_WIDTH * OLED_HEIGHT / 8];
    memset(fb, 0, sizeof(fb));

    esp_err_t err = scd41_restart(scd_device);
    if (err != ESP_OK) {
        ESP_LOGE("SCD41", "restart failed: %s", esp_err_to_name(err));
    }
    int seconds_since_data = 0;
    while (1) {
        seconds_since_data++;
        bool ready = false;
        esp_err_t err = scd41_data_ready(scd_device, &ready);
        ESP_LOGI("SCD41", "Data ready: %s (err=%d)", ready ? "true" : "false", err);
        vTaskDelay(pdMS_TO_TICKS(1000));

        if (ready) {
            memset(fb, 0, sizeof(fb));
            uint16_t co2_raw, temp_raw, rh_raw;
            err = scd41_read_measurement(scd_device, &co2_raw, &temp_raw, &rh_raw);

            if (err != ESP_OK) {
                ESP_LOGE("SCD41", "read failed: %s", esp_err_to_name(err));
                oled_draw_string(fb, 0, 0, "Sensor error");
                oled_draw_string(fb, 0, 10, esp_err_to_name(err));
            } else {
                seconds_since_data = 0;
                float temperature = scd41_temp_f(scd41_temp_c(temp_raw));
                float humidity = scd41_rh_percent(rh_raw);
                const char *quality = co2_quality(co2_raw);

                char line[22];
                snprintf(line, sizeof(line), "CO2: %u ppm (%s)", co2_raw, quality);
                oled_draw_string(fb, 0, 0, line);
                snprintf(line, sizeof(line), "Temp: %.2f F", temperature);
                oled_draw_string(fb, 0, 10, line);
                snprintf(line, sizeof(line), "RH: %.2f%%", humidity);
                oled_draw_string(fb, 0, 20, line);
                ESP_LOGI("SCD41", "Read measurement: CO2=%u ppm, Temp=%.2f °F, RH=%.2f%% (err=%d)", co2_raw, temperature, humidity, err);
            }
            
            if (oled_ok) {
                esp_err_t flush_err = oled_flush(oled_device, fb);
                if (flush_err != ESP_OK) {
                    ESP_LOGE("OLED", "Failed to flush OLED framebuffer: %s (0x%x)", esp_err_to_name(flush_err), flush_err);
                }
            }
        }
        if (seconds_since_data > 15) {
            ESP_LOGW("SCD41", "no data for %d s", seconds_since_data);
            memset(fb, 0, sizeof(fb));

            char msg[22];
            snprintf(msg, sizeof(msg), "No data: %ds", seconds_since_data);
            oled_draw_string(fb, 0, 0, msg);
            oled_draw_string(fb, 0, 10, "Check sensor");

            if (oled_ok) {
                esp_err_t flush_err = oled_flush(oled_device, fb);
                if (flush_err != ESP_OK) {
                    ESP_LOGE("OLED", "Failed to flush OLED framebuffer: %s (0x%x)", esp_err_to_name(flush_err), flush_err);
                }
            }

            // Try to re-arm the sensor, then give it another 15 s before trying again
            ESP_LOGW("SCD41", "attempting recovery restart");
            esp_err_t rerr = scd41_restart(scd_device);
            if (rerr != ESP_OK) {
                ESP_LOGE("SCD41", "recovery restart failed: %s", esp_err_to_name(rerr));
            }
            seconds_since_data = 0;
        }
    }
}