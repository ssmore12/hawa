#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

#define BME680_I2C_ADDRESS 0x77

typedef struct {
    uint16_t par_t1;
    int16_t par_t2;
    int8_t par_t3;
} bme680_calib_t;

typedef struct {
    i2c_master_dev_handle_t dev;
    bme680_calib_t calib;
} bme680_t;

esp_err_t bme680_init(bme680_t *sensor, i2c_master_dev_handle_t dev);
esp_err_t bme680_read_chip_id(i2c_master_dev_handle_t dev, uint8_t *id);
esp_err_t bme680_read_temp_c(bme680_t * sensor, float *temp_c);