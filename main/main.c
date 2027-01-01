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
#include "sps30.h"
#include "buttons.h"
#include "freertos/queue.h"

static QueueHandle_t button_queue;

typedef struct {
    const char *name;
    uint8_t addr;
    bool required;
} i2c_expected_t;

static const i2c_expected_t expected[] = {
    {"SCD41", SCD41_I2C_ADDRESS, true},
    {"OLED", OLED_I2C_ADDRESS, true},
    {"BME680", BME680_I2C_ADDRESS, false},
    {"SPS30", SPS30_I2C_ADDRESS, false},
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

// Probe every valid 7-bit address and log the ones that answer
static void i2c_scan_all(i2c_master_bus_handle_t bus) {
    int found = 0;
    for (uint8_t addr = 0x08; addr <= 0x77; addr++) {
        if (i2c_master_probe(bus, addr, 50) == ESP_OK) {
            ESP_LOGI("I2C", "scan: device answered at 0x%02X", addr);
            found++;
        }
    }
    ESP_LOGI("I2C", "scan: %d device(s) found", found);
}

static void button_task(void *args) {
    TickType_t last = xTaskGetTickCount();
    while (true) {
        button_id_t b = buttons_poll();
        if (b != BTN_NONE) {
            xQueueSend(button_queue, &b, 0);
        }
        vTaskDelayUntil(&last, pdMS_TO_TICKS(BUTTONS_POLL_MS));
    }
}

void app_main(void) {
    ESP_ERROR_CHECK(buttons_init());
    button_queue = xQueueCreate(8, sizeof(button_id_t));
    if (button_queue == NULL) { ESP_LOGE("BUTTONS", "queue create failed"); return; }
    if (xTaskCreate(button_task, "buttons", 2048, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE("BUTTONS", "task create failed"); return;
    }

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

    i2c_scan_all(bus);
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

    // add the SPS30 device to the I2C bus (read its identity once, to prove the framing works)
    i2c_device_config_t sps_device_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = SPS30_I2C_ADDRESS,
        .scl_speed_hz = 100000
    };
    i2c_master_dev_handle_t sps_device;
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &sps_device_config, &sps_device));
    uint8_t sps_major, sps_minor;
    char sps_serial[33];
    esp_err_t sps_err = sps30_read_version(sps_device, &sps_major, &sps_minor);
    if (sps_err != ESP_OK) {
        ESP_LOGE("SPS30", "version read failed: %s", esp_err_to_name(sps_err));
    } else {
        ESP_LOGI("SPS30", "firmware %u.%u", sps_major, sps_minor);
    }
    sps_err = sps30_read_serial(sps_device, sps_serial, sizeof(sps_serial));
    if (sps_err != ESP_OK) {
        ESP_LOGE("SPS30", "serial read failed: %s", esp_err_to_name(sps_err));
    } else {
        ESP_LOGI("SPS30", "serial %s", sps_serial);
    }

    bool sps_ok = (sps_err == ESP_OK) && (sps30_start_measurement(sps_device) == ESP_OK);
    if (!sps_ok) {
        ESP_LOGE("SPS30", "could not start measurement");
    }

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
    sps30_data_t pm_latest;
    bool have_pm = false;
    while (1) {
        button_id_t b;
        while (xQueueReceive(button_queue, &b, 0) == pdTRUE) {
            ESP_LOGI("BUTTONS", "%d pressed", b);
        }
        if (bme680_ok) {
            bme_err = bme680_read(&sensor, &bme_data);
            if (bme_err != ESP_OK) {
                ESP_LOGE("BME680", "Failed to read temp: %s", esp_err_to_name(bme_err));
            } else {
                have_pressure = true;
                ESP_LOGI("BME680", "Temp=%.2f °F, Pressure: %.1f hPa, Gas Resistance: %u Ω", units_c_to_f(bme_data.temp_c), (unsigned long)bme_data.pressure_pa / 100.0, bme_data.gas_ohms);
            }
        }


        if (sps_ok) {
            bool sps_ready = false;
            esp_err_t se = sps30_data_ready(sps_device, &sps_ready);
            if (se != ESP_OK) {
                ESP_LOGE("SPS30", "data-ready failed: %s", esp_err_to_name(se));
            } else if (sps_ready) {
                sps30_data_t pm;
                se = sps30_read_measurement(sps_device, &pm);
                if (se == ESP_OK) {
                    pm_latest = pm;
                    have_pm = true;
                }
                if (se != ESP_OK) {
                    ESP_LOGE("SPS30", "read failed: %s", esp_err_to_name(se));
                } else {
                    ESP_LOGI("SPS30", "PM1.0=%.1f PM2.5=%.1f PM4=%.1f PM10=%.1f ug/m3, size=%.2f um",
                             pm.pm1_0, pm.pm2_5, pm.pm4_0, pm.pm10, pm.typical_size_um);
                }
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

                // particles: show the latest SPS30 reading (or dashes until the first one arrives)
                if (have_pm) {
                    snprintf(line, sizeof(line), "PM2.5: %.1f ug/m3", pm_latest.pm2_5);
                    oled_draw_string(fb, 0, 40, line);
                    snprintf(line, sizeof(line), "PM10: %.1f ug/m3", pm_latest.pm10);
                    oled_draw_string(fb, 0, 50, line);
                } else {
                    oled_draw_string(fb, 0, 40, "PM2.5: --");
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