#include "scd41.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define CRC8_POLYNOMIAL 0x31
#define CRC8_INIT 0xff

static const uint8_t SCD41_CMD_START_PERIODIC[] = {0x21, 0xB1};
static const uint8_t SCD41_CMD_STOP_PERIODIC[]  = {0x3F, 0x86};
static const uint8_t SCD41_CMD_READY_STATUS[]  = {0xE4, 0xB8};
static const uint8_t SCD41_CMD_READ_MEASUREMENT[]  = {0xEC, 0x05};

static uint8_t sensirion_common_generate_crc(const uint8_t* data, uint16_t count) {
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

static esp_err_t scd41_parse_word(const uint8_t *buf, uint16_t *out) {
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

esp_err_t scd41_restart(i2c_master_dev_handle_t scd_device) {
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

const char *scd41_co2_quality(uint16_t ppm) {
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