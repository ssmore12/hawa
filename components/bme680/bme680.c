#include "bme680.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define BME680_REG_CHIP_ID 0xD0
#define BME680_REG_CTRL_HUM 0x72
#define BME680_REG_CTRL_MEAS 0x74
#define BME680_REG_STATUS 0x1D
#define BME680_REG_TEMP_ADC_MSB 0x22

#define BME680_MAX_ATTEMPTS 100

static esp_err_t bme680_read_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *out, size_t len) {
    return i2c_master_transmit_receive(dev, &reg, 1, out, len, 1000);
}

static esp_err_t bme680_write_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t value) {
    uint8_t buf[2] = {reg, value};
    return i2c_master_transmit(dev, buf, sizeof(buf), 1000);
}

esp_err_t bme680_read_chip_id(i2c_master_dev_handle_t dev, uint8_t *id) {
    return bme680_read_reg(dev, BME680_REG_CHIP_ID, id, 1);
}

esp_err_t bme680_read_raw_temp(i2c_master_dev_handle_t dev, uint32_t *raw) {
    // 1. configure humidity oversampling
    uint8_t osrs_h = 0x01; // Humidity oversampling x1
    esp_err_t hum_err = bme680_write_reg(dev, BME680_REG_CTRL_HUM, osrs_h);
    if (hum_err != ESP_OK) {
        return hum_err;
    }

    // 2. configure temp/pressure oversampling + start a forced measurement
    uint8_t osrs_t = 0x01; // Temperature oversampling x1
    uint8_t osrs_p = 0x01; // Pressure oversampling x1
    uint8_t mode = 0x01; // Forced mode

    uint8_t buf = (osrs_t << 5) | (osrs_p << 2) | mode;
    esp_err_t err = bme680_write_reg(dev, BME680_REG_CTRL_MEAS, buf);
    if (err != ESP_OK) {
        return err;
    }

    
    // 3. wait until the measurement is done (with a timeout)
    uint8_t status;
    int attempts = 0;
    esp_err_t status_err = bme680_read_reg(dev, BME680_REG_STATUS, &status, 1);
    
    while (status_err == ESP_OK && !(status >> 7) && attempts < BME680_MAX_ATTEMPTS) {
        attempts++;
        vTaskDelay(pdMS_TO_TICKS(10));
        status_err = bme680_read_reg(dev, BME680_REG_STATUS, &status, 1);
    }
    if (status_err != ESP_OK) {
        return status_err;
    }

    if (!(status >> 7)) {
        ESP_LOGE("BME680", "Timeout waiting for measurement to complete");
        return ESP_ERR_TIMEOUT;
    }
    
    // 4. read the 3 temperature bytes
    uint8_t temp_buf[3];
    err = bme680_read_reg(dev, BME680_REG_TEMP_ADC_MSB, temp_buf, sizeof(temp_buf)); // Read raw temperature registers
    if (err != ESP_OK) {
        return err;
    }
    // 5. combine them into one 20-bit number
    *raw = (temp_buf[0] << 12) | (temp_buf[1] << 4) | (temp_buf[2] >> 4);
    return ESP_OK;
}