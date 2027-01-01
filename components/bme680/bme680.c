#include "bme680.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define BME680_REG_CHIP_ID 0xD0
#define BME680_REG_CTRL_HUM 0x72
#define BME680_REG_CTRL_MEAS 0x74
#define BME680_REG_STATUS 0x1D
#define BME680_REG_TEMP_ADC_MSB 0x22
#define BME680_REG_PRESSURE_ADC_MSB 0x1F

#define BME680_REG_PAR_T1_LSB 0xE9
#define BME680_REG_PAR_T2_LSB 0x8A

#define BME680_REG_PAR_P1_LSB 0x8E
#define BME680_REG_PAR_P2_LSB 0x90
#define BME680_REG_PAR_P3 0x92
#define BME680_REG_PAR_P4_LSB 0x94
#define BME680_REG_PAR_P5_LSB 0x96
#define BME680_REG_PAR_P6 0x99
#define BME680_REG_PAR_P7 0x98
#define BME680_REG_PAR_P8_LSB 0x9C
#define BME680_REG_PAR_P9_LSB 0x9E
#define BME680_REG_PAR_P10 0xA0

#define BME680_REG_PAR_G2_LSB 0xEB
#define BME680_REG_RES_HEAT_VAL 0x00

#define BME680_REG_RES_HEAT_0 0x5A
#define BME680_REG_GAS_WAIT_0 0x64
#define BME680_REG_GAS_WAIT_VAL 0x65 // 150ms
#define BME680_REG_CTRL_GAS_1 0x71
#define BME680_GAS_1_RUN_GAS (1 << 4) // ctrl_gas_1: run_gas; nb_conv (bits 3:0) stays 0 = heater profile 0

#define BME680_REG_GAS_R_MSB 0x2A

static const int64_t const_array1[16] = {2147483647, 2147483647, 2147483647, 2147483647, 2147483647, 2126008810, 2147483647, 2130303777, 2147483647, 2147483647, 2143188679, 2136746228, 2147483647, 2126008810, 2147483647, 2147483647};
static const int64_t const_array2[16] = {4096000000, 2048000000, 1024000000, 512000000, 255744255, 127110228, 64000000, 32258064, 16016016, 8000000, 4000000, 2000000, 1000000, 500000, 250000, 125000};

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

    // size = 19 bytes so we can read all 10 pressure calibration coefficients at once
    uint8_t p_buf[19];
    err = bme680_read_reg(dev, BME680_REG_PAR_P1_LSB, p_buf, sizeof(p_buf));
    if (err != ESP_OK) {
        return err;
    }
    calib->par_p1 = (uint16_t)((p_buf[1] << 8) | (p_buf[0]));
    calib->par_p2 = (int16_t)((p_buf[BME680_REG_PAR_P2_LSB - BME680_REG_PAR_P1_LSB + 1] << 8) | (p_buf[BME680_REG_PAR_P2_LSB - BME680_REG_PAR_P1_LSB]));
    calib->par_p3 = (int8_t)(p_buf[BME680_REG_PAR_P3 - BME680_REG_PAR_P1_LSB]);
    calib->par_p4 = (int16_t)((p_buf[BME680_REG_PAR_P4_LSB - BME680_REG_PAR_P1_LSB + 1] << 8) | (p_buf[BME680_REG_PAR_P4_LSB - BME680_REG_PAR_P1_LSB]));
    calib->par_p5 = (int16_t)((p_buf[BME680_REG_PAR_P5_LSB - BME680_REG_PAR_P1_LSB + 1] << 8) | (p_buf[BME680_REG_PAR_P5_LSB - BME680_REG_PAR_P1_LSB]));
    calib->par_p6 = (int8_t)(p_buf[BME680_REG_PAR_P6 - BME680_REG_PAR_P1_LSB]);
    calib->par_p7 = (int8_t)(p_buf[BME680_REG_PAR_P7 - BME680_REG_PAR_P1_LSB]);
    calib->par_p8 = (int16_t)((p_buf[BME680_REG_PAR_P8_LSB - BME680_REG_PAR_P1_LSB + 1] << 8) | (p_buf[BME680_REG_PAR_P8_LSB - BME680_REG_PAR_P1_LSB]));
    calib->par_p9 = (int16_t)((p_buf[BME680_REG_PAR_P9_LSB - BME680_REG_PAR_P1_LSB + 1] << 8) | (p_buf[BME680_REG_PAR_P9_LSB - BME680_REG_PAR_P1_LSB]));
    calib->par_p10 = (uint8_t)(p_buf[BME680_REG_PAR_P10 - BME680_REG_PAR_P1_LSB]);


    uint8_t g_buf[4];
    err = bme680_read_reg(dev, BME680_REG_PAR_G2_LSB, g_buf, sizeof(g_buf));
    if (err != ESP_OK) {
        return err;
    }
    calib->par_g1 = (int8_t)(g_buf[2]);
    calib->par_g2 = (int16_t)(g_buf[1] << 8 | g_buf[0]);
    calib->par_g3 = (int8_t)(g_buf[3]);
    
    uint8_t g_buf2[5];
    err = bme680_read_reg(dev, BME680_REG_RES_HEAT_VAL, g_buf2, sizeof(g_buf2));
    if (err != ESP_OK) {
        return err;
    }
    calib->res_heat_val = (int8_t)(g_buf2[0]);
    calib->res_heat_range = (uint8_t)(g_buf2[2] >> 4) & 0x03;
    calib->range_sw_err = ((int8_t)g_buf2[4]) >> 4;

    return ESP_OK;
}

static int32_t bme680_calc_res_heat(const bme680_calib_t *calib, int32_t target_c, int32_t amb_c) {
    int32_t var1 = (((int32_t)amb_c * calib->par_g3) / 10) << 8;
    int32_t var2 = (calib->par_g1 + 784) * (((((calib->par_g2 + 154009) * target_c * 5) / 100) + 3276800) / 10);
    int32_t var3 = var1 + (var2 >> 1);
    int32_t var4 = (var3 / (calib->res_heat_range + 4));
    int32_t var5 = (131 * calib->res_heat_val) + 65536;
    int32_t res_heat_x100 = (int32_t)(((var4 / var5) - 250) * 34);
    int32_t res_heat_x = (uint8_t)((res_heat_x100 + 50) / 100);

    return res_heat_x;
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

static uint32_t bme680_compensate_pressure(const bme680_calib_t *calib, uint32_t press_adc, int32_t t_fine) {
    int32_t var1 = ((int32_t)t_fine >> 1) - 64000;
    int32_t var2 = ((((var1 >> 2) * (var1 >> 2)) >> 11) * (int32_t)calib->par_p6) >> 2;
    var2 = var2 + ((var1 * (int32_t)calib->par_p5) << 1);
    var2 = (var2 >> 2) + ((int32_t)calib->par_p4 << 16);
    var1 = (((((var1 >> 2) * (var1 >> 2)) >> 13) * ((int32_t)calib->par_p3 << 5)) >>3) + (((int32_t)calib->par_p2 * var1) >> 1);
    var1 = var1 >> 18;
    var1 = ((32768 + var1) * (int32_t)calib->par_p1) >> 15;
    uint32_t press_comp = 1048576 - press_adc;
    press_comp = (uint32_t)((press_comp - (var2 >> 12)) * ((uint32_t)3125));

    if (press_comp >= (1 << 30))
        press_comp = ((press_comp / (uint32_t)var1) << 1);
    else
        press_comp = ((press_comp << 1) / (uint32_t)var1);

    var1 = ((int32_t)calib->par_p9 * (int32_t)(((press_comp >> 3) * (press_comp >> 3)) >> 13)) >> 12;
    var2 = ((int32_t)(press_comp >> 2) * (int32_t)calib->par_p8) >> 13;
    
    int32_t var3 = ((int32_t)(press_comp >> 8) * (int32_t)(press_comp >> 8) * (int32_t)(press_comp >> 8) * (int32_t)calib->par_p10) >> 17;
    press_comp = (int32_t)(press_comp) + ((var1 + var2 + var3 + ((int32_t)calib->par_p7 << 7)) >> 4);
    return press_comp;
}

static uint32_t bme680_calc_gas_res(const bme680_calib_t *calib, uint16_t gas_adc, uint8_t gas_range) {
    int64_t var1 = (int64_t)(((1340 + (5 * (int64_t)calib->range_sw_err)) * ((int64_t)const_array1[gas_range])) >> 16);
    int64_t var2 = (int64_t)(gas_adc << 15) - (int64_t)(1 << 24) + var1;
    return (uint32_t)((((int64_t)(const_array2[gas_range] * (int64_t)var1) >> 9) + (var2 >> 1)) / var2);
}

static esp_err_t bme680_read_raw(i2c_master_dev_handle_t dev, bme_raw_t *raw_data) {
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
    
    // 4. read the 6 temperature and pressure bytes
    uint8_t data[6];
    err = bme680_read_reg(dev, BME680_REG_PRESSURE_ADC_MSB, data, sizeof(data)); // Read raw registers
    if (err != ESP_OK) {
        return err;
    }
    // 5. combine them into 20-bit number
    raw_data->pressure = (data[0] << 12) | (data[1] << 4) | (data[2] >> 4);
    raw_data->temp = (data[3] << 12) | (data[4] << 4) | (data[5] >> 4);

    uint8_t gas_buf[2];
    err = bme680_read_reg(dev, BME680_REG_GAS_R_MSB, gas_buf, sizeof(gas_buf));
    if (err != ESP_OK) {
        return err;
    }
    raw_data->gas_res_adc = (uint16_t)((gas_buf[0] << 2) | (gas_buf[1] >> 6));
    raw_data->gas_range = gas_buf[1] & 0x0F;
    raw_data->gas_valid = (gas_buf[1] >> 5) & 1;
    raw_data->heat_stab = (gas_buf[1] >> 4) & 1;

    return ESP_OK;
}

esp_err_t bme680_init(bme680_t *sensor, i2c_master_dev_handle_t dev) {
    sensor->dev = dev;

    esp_err_t err = bme680_read_calib(dev, &sensor->calib);

    if (err != ESP_OK) {
        return err;
    }
    
    int32_t res_heat = bme680_calc_res_heat(&sensor->calib, 320, 25);
    err = bme680_write_reg(dev, BME680_REG_RES_HEAT_0, res_heat);
    if (err != ESP_OK) {
        return err;
    }

    err = bme680_write_reg(dev, BME680_REG_GAS_WAIT_0, BME680_REG_GAS_WAIT_VAL);
    if (err != ESP_OK) {
        return err;
    }

    // Write "off" explicitly: the chip keeps its registers when only the ESP32 resets
    return bme680_set_gas_enabled(sensor, false);
}

esp_err_t bme680_set_gas_enabled(bme680_t *sensor, bool on) {
    // In forced mode the heater only runs during the gas phase, so clearing run_gas also keeps it cold
    esp_err_t err = bme680_write_reg(sensor->dev, BME680_REG_CTRL_GAS_1, on ? BME680_GAS_1_RUN_GAS : 0);
    if (err == ESP_OK) {
        sensor->gas_enabled = on;
    }
    return err;
}

esp_err_t bme680_read(bme680_t *sensor, bme680_data_t *out) {
    bme_raw_t raw_data;

    esp_err_t err = bme680_read_raw(sensor->dev, &raw_data);
    if (err != ESP_OK) {
        return err;
    }

    int32_t t_fine;
    int32_t temp = bme680_compensate_temp(&sensor->calib, raw_data.temp, &t_fine);
    out->pressure_pa = bme680_compensate_pressure(&sensor->calib, raw_data.pressure, t_fine);
    out->temp_c = temp / 100.0f;
    // With gas off the gas registers can still hold an old result, so do not report them
    out->gas_valid = sensor->gas_enabled && raw_data.gas_valid && raw_data.heat_stab;
    out->gas_ohms = out->gas_valid ? bme680_calc_gas_res(&sensor->calib, raw_data.gas_res_adc, raw_data.gas_range) : 0;
    
    return ESP_OK;
}