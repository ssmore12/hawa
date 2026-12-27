#include <stdio.h>
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "scd41.h"
#include "units.h"
#include "oled.h"
#include "bme680.h"


typedef struct {
    const char *name;
    uint8_t addr;
    bool required;
} i2c_expected_t;

static const i2c_expected_t expected[] = {
    {"SCD41", SCD41_I2C_ADDRESS, true},
    {"OLED", OLED_I2C_ADDRESS, true},
    {"BME680", BME680_I2C_ADDRESS, false},
};

// Function to check if expected devices are present on the I2C bus
static int i2c_check_devices(i2c_master_bus_handle_t bus) {
    int missing_required = 0;
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        esp_err_t err = i2c_master_probe(bus, expected[i].addr, 50);
        if (err == ESP_OK) {
            ESP_LOGI("I2C", "%s (0x%02X): OK", expected[i].name, expected[i].addr);
        } else {
            ESP_LOGE("I2C", "%s (0x%02X): NOT FOUND (%s)%s",
                     expected[i].name, expected[i].addr, esp_err_to_name(err),
                     expected[i].required ? "" : " [optional]");
            if (expected[i].required) {
                missing_required++;
            }
        }
    }
    return missing_required;
}

void app_main(void) {    
    i2c_master_bus_config_t bus_config = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = GPIO_NUM_4,
        .scl_io_num = GPIO_NUM_5,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags = {
            .enable_internal_pullup = true
        }
    };
    
    i2c_master_bus_handle_t bus;

    ESP_LOGI("SCD41", "Creating I2C bus...");
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_config, &bus));

    int missing = i2c_check_devices(bus);
    if (missing > 0) {
        ESP_LOGE("I2C", "%d required device(s) missing, check wiring", missing);
    }
    
    // add the SCD41 device to the I2C bus
    i2c_device_config_t scd_device_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = SCD41_I2C_ADDRESS,
        .scl_speed_hz = 100000
    };
    i2c_master_dev_handle_t scd_device;
    ESP_LOGI("SCD41", "Adding SCD41 device to I2C bus...");
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &scd_device_config, &scd_device));

    // add the BME680 device to the I2C bus
    i2c_device_config_t bme_device_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BME680_I2C_ADDRESS,
        .scl_speed_hz = 100000
    };
    i2c_master_dev_handle_t bme_device;
    ESP_LOGI("BME680", "Adding BME680 device to I2C bus...");
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &bme_device_config, &bme_device));

    // add the OLED device to the I2C bus
    i2c_device_config_t oled_device_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = OLED_I2C_ADDRESS,
        .scl_speed_hz = 100000
    };
    i2c_master_dev_handle_t oled_device;
    ESP_LOGI("OLED", "Adding OLED device to I2C bus...");
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &oled_device_config, &oled_device));

    bool oled_ok = (oled_init(oled_device) == ESP_OK);
    uint8_t fb[OLED_FB_SIZE];
    memset(fb, 0, sizeof(fb));

    esp_err_t err = scd41_restart(scd_device);
    if (err != ESP_OK) {
        ESP_LOGE("SCD41", "restart failed: %s", esp_err_to_name(err));
    }
    
    uint8_t bme_id;
    esp_err_t bme_err = bme680_read_chip_id(bme_device, &bme_id);
    if (bme_err != ESP_OK) {
        ESP_LOGE("BME680", "Failed to read chip ID: %s", esp_err_to_name(bme_err));
    } else {
        ESP_LOGI("BME680", "Chip ID: 0x%02X", bme_id);
    }
    bme680_t sensor;
    bool bme680_ok = false;
    bme_err = bme680_init(&sensor, bme_device);
    if (bme_err != ESP_OK) {
        ESP_LOGE("BME680", "Failed to initialize BME680");
    } else {
        bme680_ok = true;
    }
    

    int seconds_since_data = 0;
    bme680_data_t bme_data;
    bool have_pressure = false;
    while (1) {
        if (bme680_ok) {
            bme_err = bme680_read(&sensor, &bme_data);
            if (bme_err != ESP_OK) {
                ESP_LOGE("BME680", "Failed to read temp: %s", esp_err_to_name(bme_err));
            } else {
                have_pressure = true;
                ESP_LOGI("BME680", "Temp=%.2f °F, Pressure: %.1f hPa, Gas Resistance: %u Ω", units_c_to_f(bme_data.temp_c), (unsigned long)bme_data.pressure_pa / 100.0, bme_data.gas_ohms);
            }
        }


        seconds_since_data++;
        bool ready = false;
        esp_err_t err = scd41_data_ready(scd_device, &ready);
        ESP_LOGI("SCD41", "Data ready: %s (err=%d)", ready ? "true" : "false", err);
        vTaskDelay(pdMS_TO_TICKS(1000));

        if (ready) {
            memset(fb, 0, sizeof(fb));
            uint16_t co2_raw, temp_raw, rh_raw;
            err = scd41_read_measurement(scd_device, &co2_raw, &temp_raw, &rh_raw);

            if (err != ESP_OK) {
                ESP_LOGE("SCD41", "read failed: %s", esp_err_to_name(err));
                oled_draw_string(fb, 0, 0, "Sensor error");
                oled_draw_string(fb, 0, 10, esp_err_to_name(err));
            } else {
                seconds_since_data = 0;
                float temperature = units_c_to_f(scd41_temp_c(temp_raw));
                float humidity = scd41_rh_percent(rh_raw);
                const char *quality = scd41_co2_quality(co2_raw);

                char line[22];
                snprintf(line, sizeof(line), "CO2: %u ppm (%s)", co2_raw, quality);
                oled_draw_string(fb, 0, 0, line);
                snprintf(line, sizeof(line), "Temp: %.2f F", temperature);
                oled_draw_string(fb, 0, 10, line);
                snprintf(line, sizeof(line), "RH: %.2f%%", humidity);
                oled_draw_string(fb, 0, 20, line);
                if (have_pressure) {
                    float pressure = (unsigned long)bme_data.pressure_pa / 100.0;
                    snprintf(line, sizeof(line), "Press: %.1f hPa", pressure);
                    oled_draw_string(fb, 0, 30, line);
                    ESP_LOGI("SCD41", "Read measurement: CO2=%u ppm, Temp=%.2f °F, RH=%.2f%%, Press: %.1f hPa (err=%d)", co2_raw, temperature, humidity, pressure, err);
                } else {
                    ESP_LOGI("SCD41", "Read measurement: CO2=%u ppm, Temp=%.2f °F, RH=%.2f%%, Press: N/A (err=%d)", co2_raw, temperature, humidity, err);
                }
                
            }
            
            if (oled_ok) {
                esp_err_t flush_err = oled_flush(oled_device, fb);
                if (flush_err != ESP_OK) {
                    ESP_LOGE("OLED", "Failed to flush OLED framebuffer: %s (0x%x)", esp_err_to_name(flush_err), flush_err);
                }
            }
        }
        if (seconds_since_data > 15) {
            ESP_LOGW("SCD41", "no data for %d s", seconds_since_data);
            memset(fb, 0, sizeof(fb));

            char msg[22];
            snprintf(msg, sizeof(msg), "No data: %ds", seconds_since_data);
            oled_draw_string(fb, 0, 0, msg);
            oled_draw_string(fb, 0, 10, "Check sensor");

            if (oled_ok) {
                esp_err_t flush_err = oled_flush(oled_device, fb);
                if (flush_err != ESP_OK) {
                    ESP_LOGE("OLED", "Failed to flush OLED framebuffer: %s (0x%x)", esp_err_to_name(flush_err), flush_err);
                }
            }

            // Try to re-arm the sensor, then give it another 15 s before trying again
            ESP_LOGW("SCD41", "attempting recovery restart");
            esp_err_t rerr = scd41_restart(scd_device);
            if (rerr != ESP_OK) {
                ESP_LOGE("SCD41", "recovery restart failed: %s", esp_err_to_name(rerr));
            }
            seconds_since_data = 0;
        }
    }
}