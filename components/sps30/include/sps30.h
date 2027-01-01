#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

#define SPS30_I2C_ADDRESS 0x69

/** Read the firmware version (major.minor). */
esp_err_t sps30_read_version(i2c_master_dev_handle_t dev, uint8_t *major, uint8_t *minor);

/** Read the serial number as a NUL-terminated string. buf_len must be at least 33. */
esp_err_t sps30_read_serial(i2c_master_dev_handle_t dev, char *buf, size_t buf_len);

/** One measurement: mass concentrations in ug/m3, number concentrations in #/cm3, size in um. */
typedef struct {
    float pm1_0, pm2_5, pm4_0, pm10;                 /* mass concentration */
    float nc0_5, nc1_0, nc2_5, nc4_0, nc10;          /* number concentration */
    float typical_size_um;
} sps30_data_t;

/** Start measuring (spins up the fan, float output). First valid data takes 8-30 s. */
esp_err_t sps30_start_measurement(i2c_master_dev_handle_t dev);

/** Stop measuring (fan off, back to idle). */
esp_err_t sps30_stop_measurement(i2c_master_dev_handle_t dev);

/** Is a new measurement waiting to be read? */
esp_err_t sps30_data_ready(i2c_master_dev_handle_t dev, bool *ready);

/** Read the 10 measured values. Call only after sps30_data_ready() says true. */
esp_err_t sps30_read_measurement(i2c_master_dev_handle_t dev, sps30_data_t *out);

/** Run the fan at full speed for 10 s to blow dust out. Measurement mode only; readings pause meanwhile. */
esp_err_t sps30_start_fan_cleaning(i2c_master_dev_handle_t dev);
