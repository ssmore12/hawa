#include "scd41.h"
#include "sensirion_common.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const uint8_t SCD41_CMD_START_PERIODIC[] = {0x21, 0xB1};
static const uint8_t SCD41_CMD_STOP_PERIODIC[]  = {0x3F, 0x86};
static const uint8_t SCD41_CMD_READY_STATUS[]  = {0xE4, 0xB8};
static const uint8_t SCD41_CMD_READ_MEASUREMENT[]  = {0xEC, 0x05};
#define SCD41_CMD_SET_ASC   0x2416
#define SCD41_CMD_FORCED_RECAL 0x362F

static esp_err_t scd41_parse_word(const uint8_t *buf, uint16_t *out) {
    // check crc
    uint8_t crc = sensirion_crc8(buf, 2);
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
/* Send a 16-bit command followed by one argument word and its CRC. */
static esp_err_t scd41_write_cmd_arg(i2c_master_dev_handle_t dev, uint16_t cmd, uint16_t arg) {
    uint8_t arg_bytes[2] = {(uint8_t)(arg >> 8), (uint8_t)(arg & 0xFF)};
    uint8_t buf[5] = {(uint8_t)(cmd >> 8), (uint8_t)(cmd & 0xFF), arg_bytes[0], arg_bytes[1],
                      sensirion_crc8(arg_bytes, 2)};
    return i2c_master_transmit(dev, buf, sizeof(buf), 1000);
}

/* These commands are only accepted while periodic measurement is stopped. */
static esp_err_t scd41_stop_for_command(i2c_master_dev_handle_t dev) {
    esp_err_t err = i2c_master_transmit(dev, SCD41_CMD_STOP_PERIODIC, 2, 1000);
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    return err;
}

esp_err_t scd41_set_asc(i2c_master_dev_handle_t dev, bool enabled) {
    esp_err_t err = scd41_stop_for_command(dev);
    if (err != ESP_OK) {
        return err;
    }
    err = scd41_write_cmd_arg(dev, SCD41_CMD_SET_ASC, enabled ? 1 : 0);
    vTaskDelay(pdMS_TO_TICKS(2));   /* command execution time is 1 ms */
    esp_err_t restart_err = i2c_master_transmit(dev, SCD41_CMD_START_PERIODIC, 2, 1000);
    return err != ESP_OK ? err : restart_err;
}

esp_err_t scd41_forced_recal(i2c_master_dev_handle_t dev, uint16_t target_ppm, int *correction_ppm) {
    esp_err_t err = scd41_stop_for_command(dev);
    if (err != ESP_OK) {
        return err;
    }
    uint8_t buf[3] = {0};
    err = scd41_write_cmd_arg(dev, SCD41_CMD_FORCED_RECAL, target_ppm);
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(400));   /* execution time 400 ms */
        err = i2c_master_receive(dev, buf, sizeof(buf), 1000);
    }
    uint16_t word = 0;
    if (err == ESP_OK) {
        err = scd41_parse_word(buf, &word);
    }
    esp_err_t restart_err = i2c_master_transmit(dev, SCD41_CMD_START_PERIODIC, 2, 1000);
    if (err != ESP_OK) {
        return err;
    }
    if (word == 0xFFFF) {
        return ESP_FAIL;   /* failed: sensor was not measuring long enough */
    }
    if (correction_ppm) {
        *correction_ppm = (int)word - 0x8000;   /* datasheet: correction = word - 0x8000 */
    }
    return restart_err;
}
