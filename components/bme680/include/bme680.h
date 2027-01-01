#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

#define BME680_I2C_ADDRESS 0x77

typedef struct {
    // TEMPERATURE CALIBRATION COEFFICIENTS
    uint16_t par_t1;
    int16_t par_t2;
    int8_t par_t3;

    // PRESSURE CALIBRATION COEFFICIENTS
    uint16_t par_p1;
    int16_t par_p2;
    int8_t par_p3;
    int16_t par_p4;
    int16_t par_p5;
    int8_t par_p6;
    int8_t par_p7;
    int16_t par_p8;
    int16_t par_p9;
    uint8_t par_p10;

    // GAS RESISTANCE CALIBRATION COEFFICIENTS
    int8_t par_g1;
    int16_t par_g2;
    int8_t par_g3;
    
    uint8_t res_heat_range;
    int8_t res_heat_val;
    int8_t range_sw_err;
} bme680_calib_t;

typedef struct {
    i2c_master_dev_handle_t dev;
    bme680_calib_t calib;
    bool gas_enabled;   // what we last told the chip (run_gas)
} bme680_t;

typedef struct {
    uint32_t temp;
    uint32_t pressure;
    uint16_t gas_res_adc;
    uint8_t gas_range;
    bool gas_valid;
    bool heat_stab;
} bme_raw_t;

typedef struct {
    float temp_c;
    uint32_t pressure_pa;
    uint32_t gas_ohms;
    bool gas_valid;
} bme680_data_t;

esp_err_t bme680_init(bme680_t *sensor, i2c_master_dev_handle_t dev);
esp_err_t bme680_read_chip_id(i2c_master_dev_handle_t dev, uint8_t *id);
esp_err_t bme680_read(bme680_t *sensor, bme680_data_t *data);

// Gas measurement (and its heater) on or off. Off after bme680_init. While off, bme680_read reports
// gas_valid = false and gas_ohms = 0; temperature and pressure are not affected.
esp_err_t bme680_set_gas_enabled(bme680_t *sensor, bool on);
