#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

#define SCD41_I2C_ADDRESS 0x62

esp_err_t scd41_restart(i2c_master_dev_handle_t scd_device);
esp_err_t scd41_data_ready(i2c_master_dev_handle_t dev, bool *ready);
esp_err_t scd41_read_measurement(i2c_master_dev_handle_t dev, uint16_t *co2_raw, uint16_t *temp_raw, uint16_t *rh_raw);

float scd41_temp_c(uint16_t temp_raw);
float scd41_temp_f(float temp_c);
float scd41_rh_percent(uint16_t rh_raw);
const char *scd41_co2_quality(uint16_t ppm);