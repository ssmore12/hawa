#include "bme680.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define BME680_REG_CHIP_ID 0xD0
#define BME680_REG_CTRL_HUM 0x72
#define BME680_REG_CTRL_MEAS 0x74
#define BME680_REG_STATUS 0x1D
#define BME680_REG_TEMP_ADC_MSB 0x22

#define BME680_REG_PAR_T1_LSB 0xE9
#define BME680_REG_PAR_T2_LSB 0x8A

#define BME680_MAX_ATTEMPTS 100

static esp_err_t bme680_read_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *out, size_t len) {
    return i2c_master_transmit_receive(dev, &reg, 1, out, len, 1000);
}

static esp_err_t bme680_write_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t value) {
    uint8_t buf[2] = {reg, value};
    return i2c_master_transmit(dev, buf, sizeof(buf), 1000);
}

static esp_err_t bme680_read_calib(i2c_master_dev_handle_t dev, bme680_calib_t *calib) {
    uint8_t par_t1_buf[2];
    esp_err_t err = bme680_read_reg(dev, BME680_REG_PAR_T1_LSB, par_t1_buf, sizeof(par_t1_buf));
    if (err != ESP_OK) {
        return err;
    }


    // size = 3 bytes so we can read 2 bytes of par_t2 and 1 byte of par_t3
    uint8_t buf[3];
    err = bme680_read_reg(dev, BME680_REG_PAR_T2_LSB, buf, sizeof(buf));
    if (err != ESP_OK) {
        return err;
    }
    calib->par_t1 = (uint16_t)((par_t1_buf[1] << 8) | (par_t1_buf[0]));
    calib->par_t2 = (int16_t)((buf[1] << 8) | (buf[0]));
    calib->par_t3 = (int8_t)buf[2];

    return ESP_OK;
}

static int32_t bme680_compensate_temp(const bme680_calib_t *calib, uint32_t temp_adc, int32_t *t_fine) {
    int32_t var1 = ((int32_t)temp_adc >> 3) - ((int32_t)calib->par_t1 << 1);
    int32_t var2 = (var1 * (int32_t)calib->par_t2) >> 11;
    int32_t var3 = ((((var1 >> 1) * (var1 >> 1)) >> 12) * ((int32_t)calib->par_t3 << 4)) >> 14;

    *t_fine = var2 + var3;
    int32_t temp_comp = ((*t_fine * 5) + 128) >> 8;
    return temp_comp;
}

esp_err_t bme680_read_chip_id(i2c_master_dev_handle_t dev, uint8_t *id) {
    return bme680_read_reg(dev, BME680_REG_CHIP_ID, id, 1);
}

static esp_err_t bme680_read_raw_temp(i2c_master_dev_handle_t dev, uint32_t *raw) {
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

esp_err_t bme680_init(bme680_t *sensor, i2c_master_dev_handle_t dev) {
    sensor->dev = dev;

    return bme680_read_calib(dev, &sensor->calib);
}

esp_err_t bme680_read_temp_c(bme680_t *sensor, float *temp_c) {
    uint32_t raw;

    esp_err_t err = bme680_read_raw_temp(sensor->dev, &raw);
    if (err != ESP_OK) {
        return err;
    }

    int32_t t_fine;
    int32_t temp = bme680_compensate_temp(&sensor->calib, raw, &t_fine);
    *temp_c = temp / 100.0f;
    return ESP_OK;
}