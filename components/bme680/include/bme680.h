#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

#define BME680_I2C_ADDRESS 0x77

esp_err_t bme680_read_chip_id(i2c_master_dev_handle_t dev, uint8_t *id);
esp_err_t bme680_read_raw_temp(i2c_master_dev_handle_t dev, uint32_t *raw);
