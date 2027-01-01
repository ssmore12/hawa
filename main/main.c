#include <stdio.h>
#include <string.h>
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "scd41.h"
#include "units.h"
#include "oled.h"
#include "bme680.h"
#include "sps30.h"
#include "buttons.h"
#include "ui.h"
#include "screens.h"

#define SENSOR_PERIOD_MS 1000
#define OLED_I2C_SPEED_HZ 400000
#define CO2_STALE_S 15
#define CO2_REFERENCE_PPM 420   /* outdoor air, used for forced recalibration */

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

/* Everything the main loop needs, in one place. */
typedef struct {
    ui_state_t ui;
    screen_data_t data;
    uint8_t fb[OLED_FB_SIZE];

    i2c_master_dev_handle_t scd, bme_dev, oled, sps;
    bme680_t bme;
    bool oled_ok, bme_ok, sps_ok;

    int seconds_since_co2;
    bool first_co2_seen;
} app_t;

static app_t app;
static QueueHandle_t button_queue;
static SemaphoreHandle_t data_lock;     /* guards app.data: written by the sensor task, read by the UI */
static SemaphoreHandle_t sensor_lock;   /* one user of the sensors at a time: polling vs menu actions */
static screen_data_t live;              /* the sensor task's own working copy; published into app.data */

static uint32_t now_ms(void) {
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void add_probe_fail(const char *name, const char *reason) {
    screen_data_t *d = &app.data;
    if (d->probe_count < SCREENS_MAX_PROBE_FAILS) {
        d->probe[d->probe_count].name = name;
        d->probe[d->probe_count].reason = reason;
        d->probe_count++;
    }
}

// Check if expected devices answer on the I2C bus; each one that does not goes on the sensor-check list
static void i2c_check_devices(i2c_master_bus_handle_t bus) {
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        esp_err_t err = i2c_master_probe(bus, expected[i].addr, 50);
        if (err == ESP_OK) {
            ESP_LOGI("I2C", "%s (0x%02X): OK", expected[i].name, expected[i].addr);
        } else {
            ESP_LOGE("I2C", "%s (0x%02X): NOT FOUND (%s)%s",
                     expected[i].name, expected[i].addr, esp_err_to_name(err),
                     expected[i].required ? "" : " [optional]");
            add_probe_fail(expected[i].name, "Not answering");
        }
    }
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

/* ---- UI actions: what the state machine asks for ---- */

static void apply_result(ui_result_t r) {
    const ui_settings_t *s = &app.ui.settings;
    esp_err_t err = ESP_OK;
    switch (r.action) {
    case UI_ACT_NONE:
        break;
    case UI_ACT_APPLY_BRIGHTNESS:
        if (app.oled_ok) err = oled_set_contrast(app.oled, (uint8_t)(s->brightness * 25));
        break;
    case UI_ACT_APPLY_VOC:
        /* TODO (driver work): gate the BME680 gas heater on s->voc_on (ctrl_gas_1 run_gas bit). */
        ESP_LOGW("UI", "VOC sensor %s requested; BME680 heater gating not implemented yet", s->voc_on ? "on" : "off");
        break;
    case UI_ACT_APPLY_ASC:
        xSemaphoreTake(sensor_lock, portMAX_DELAY);
        err = scd41_set_asc(app.scd, s->asc_on);
        xSemaphoreGive(sensor_lock);
        ESP_LOGI("UI", "SCD41 auto-cal %s: %s", s->asc_on ? "on" : "off", esp_err_to_name(err));
        break;
    case UI_ACT_SAVE_SETTINGS:
        /* TODO: write the settings struct to NVS */
        break;
    case UI_ACT_RETRY_SENSORS:
        ESP_LOGW("UI", "retrying sensors: restarting");
        esp_restart();
        break;
    case UI_ACT_START_FAN_CLEAN:
        if (app.sps_ok) {
            xSemaphoreTake(sensor_lock, portMAX_DELAY);
            err = sps30_start_fan_cleaning(app.sps);
            xSemaphoreGive(sensor_lock);
        }
        ESP_LOGI("UI", "SPS30 fan clean: %s", esp_err_to_name(err));
        break;
    case UI_ACT_START_FORCED_RECAL:
        ESP_LOGI("UI", "CO2 recalibration: waiting 3 minutes in reference air");
        break;
    case UI_ACT_RUN_FORCED_RECAL: {
        int correction = 0;
        xSemaphoreTake(sensor_lock, portMAX_DELAY);
        err = scd41_forced_recal(app.scd, CO2_REFERENCE_PPM, &correction);
        ESP_LOGI("UI", "CO2 recalibration: %s (correction %d ppm)", esp_err_to_name(err), correction);
        app.seconds_since_co2 = 0;
        xSemaphoreGive(sensor_lock);
        break;
    }
    case UI_ACT_DISPLAY_OFF:
    case UI_ACT_DISPLAY_ON:
        break;   /* the screen-off page is a blank frame with a dot; the panel stays on */
    }
    if (err != ESP_OK) {
        ESP_LOGE("UI", "action %d failed: %s", (int)r.action, esp_err_to_name(err));
    }
}

/* ---- sensors: poll once per SENSOR_PERIOD_MS, update app.data ---- */

static void poll_sensors(void) {
    screen_data_t *d = &live;

    if (app.bme_ok) {
        bme680_data_t bme;
        esp_err_t err = bme680_read(&app.bme, &bme);
        if (err != ESP_OK) {
            ESP_LOGE("BME680", "Failed to read: %s", esp_err_to_name(err));
        } else {
            d->have_pressure = true;
            d->pressure_pa = (float)bme.pressure_pa;
            ESP_LOGI("BME680", "Temp=%.2f °F, Pressure: %.1f hPa, Gas Resistance: %u Ω",
                     units_c_to_f(bme.temp_c), (double)bme.pressure_pa / 100.0, (unsigned)bme.gas_ohms);
        }
    }

    if (app.sps_ok) {
        bool ready = false;
        esp_err_t err = sps30_data_ready(app.sps, &ready);
        if (err != ESP_OK) {
            ESP_LOGE("SPS30", "data-ready failed: %s", esp_err_to_name(err));
        } else if (ready) {
            sps30_data_t pm;
            err = sps30_read_measurement(app.sps, &pm);
            if (err != ESP_OK) {
                ESP_LOGE("SPS30", "read failed: %s", esp_err_to_name(err));
            } else {
                d->have_pm = true;
                d->pm2_5 = pm.pm2_5;
                ESP_LOGI("SPS30", "PM1.0=%.1f PM2.5=%.1f PM4=%.1f PM10=%.1f ug/m3, size=%.2f um",
                         pm.pm1_0, pm.pm2_5, pm.pm4_0, pm.pm10, pm.typical_size_um);
            }
        }
    }

    app.seconds_since_co2++;
    bool ready = false;
    esp_err_t err = scd41_data_ready(app.scd, &ready);
    if (err != ESP_OK) {
        ESP_LOGE("SCD41", "data-ready failed: %s", esp_err_to_name(err));
    } else if (ready) {
        uint16_t co2_raw, temp_raw, rh_raw;
        err = scd41_read_measurement(app.scd, &co2_raw, &temp_raw, &rh_raw);
        if (err != ESP_OK) {
            ESP_LOGE("SCD41", "read failed: %s", esp_err_to_name(err));
        } else {
            app.seconds_since_co2 = 0;
            d->have_co2 = true;
            d->co2_ppm = co2_raw;
            d->have_env = true;
            d->temp_c = (float)scd41_temp_c(temp_raw);
            d->rh_percent = (float)scd41_rh_percent(rh_raw);
            ESP_LOGI("SCD41", "CO2=%u ppm, Temp=%.2f °F, RH=%.2f%%", co2_raw, units_c_to_f(d->temp_c), d->rh_percent);
        }
    }

    if (app.seconds_since_co2 > CO2_STALE_S) {
        ESP_LOGW("SCD41", "no data for %d s, attempting recovery restart", app.seconds_since_co2);
        d->have_co2 = false;
        d->have_env = false;
        esp_err_t rerr = scd41_restart(app.scd);
        if (rerr != ESP_OK) {
            ESP_LOGE("SCD41", "recovery restart failed: %s", esp_err_to_name(rerr));
        }
        app.seconds_since_co2 = 0;   /* give it another 15 s before trying again */
    }
}

/* Runs beside the UI so slow sensor reads never stall the animation. */
static void sensor_task(void *args) {
    TickType_t last = xTaskGetTickCount();
    while (true) {
        xSemaphoreTake(sensor_lock, portMAX_DELAY);
        poll_sensors();
        xSemaphoreGive(sensor_lock);

        xSemaphoreTake(data_lock, portMAX_DELAY);
        app.data = live;
        xSemaphoreGive(data_lock);

        vTaskDelayUntil(&last, pdMS_TO_TICKS(SENSOR_PERIOD_MS));
    }
}

static void redraw(uint32_t t) {
    screen_data_t snapshot;
    xSemaphoreTake(data_lock, portMAX_DELAY);
    snapshot = app.data;
    xSemaphoreGive(data_lock);
    screens_draw(app.fb, &app.ui, &snapshot, t);
    if (app.oled_ok) {
        esp_err_t err = oled_flush(app.oled, app.fb);
        if (err != ESP_OK) {
            ESP_LOGE("OLED", "Failed to flush OLED framebuffer: %s (0x%x)", esp_err_to_name(err), err);
        }
    }
}

void app_main(void) {
    ESP_ERROR_CHECK(buttons_init());
    button_queue = xQueueCreate(8, sizeof(button_id_t));
    if (button_queue == NULL || xTaskCreate(button_task, "buttons", 2048, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE("BUTTONS", "could not start the button task");
        return;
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
    data_lock = xSemaphoreCreateMutex();
    sensor_lock = xSemaphoreCreateMutex();
    if (data_lock == NULL || sensor_lock == NULL) {
        ESP_LOGE("APP", "could not create locks");
        return;
    }

    i2c_master_bus_handle_t bus;
    ESP_LOGI("I2C", "Creating I2C bus...");
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_config, &bus));

    i2c_scan_all(bus);
    i2c_check_devices(bus);

    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .scl_speed_hz = 100000,
    };
    cfg.device_address = SCD41_I2C_ADDRESS;
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &cfg, &app.scd));
    cfg.device_address = BME680_I2C_ADDRESS;
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &cfg, &app.bme_dev));
    cfg.device_address = OLED_I2C_ADDRESS;
    cfg.scl_speed_hz = OLED_I2C_SPEED_HZ;   /* SH1106 does 400 kHz; only its transactions run that fast */
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &cfg, &app.oled));
    cfg.scl_speed_hz = 100000;
    cfg.device_address = SPS30_I2C_ADDRESS;
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &cfg, &app.sps));

    ui_init(&app.ui, NULL);
    app.oled_ok = (oled_init(app.oled) == ESP_OK);
    if (app.oled_ok) {
        oled_set_contrast(app.oled, (uint8_t)(app.ui.settings.brightness * 25));
    }
    redraw(now_ms());   /* first splash frame as early as possible */

    esp_err_t err = scd41_restart(app.scd);
    if (err != ESP_OK) {
        ESP_LOGE("SCD41", "restart failed: %s", esp_err_to_name(err));
    }

    uint8_t bme_id;
    err = bme680_read_chip_id(app.bme_dev, &bme_id);
    if (err != ESP_OK) {
        ESP_LOGE("BME680", "Failed to read chip ID: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI("BME680", "Chip ID: 0x%02X", bme_id);
        app.bme_ok = (bme680_init(&app.bme, app.bme_dev) == ESP_OK);
        if (!app.bme_ok) {
            ESP_LOGE("BME680", "Failed to initialize BME680");
            add_probe_fail("BME680", "Garbled reply");
        }
    }

    uint8_t sps_major, sps_minor;
    err = sps30_read_version(app.sps, &sps_major, &sps_minor);
    if (err == ESP_OK) {
        ESP_LOGI("SPS30", "firmware %u.%u", sps_major, sps_minor);
        app.sps_ok = (sps30_start_measurement(app.sps) == ESP_OK);
        if (!app.sps_ok) {
            add_probe_fail("SPS30", "Won't start");
        }
    } else {
        ESP_LOGE("SPS30", "version read failed: %s", esp_err_to_name(err));   /* the boot check already listed it */
    }

    app.data.pm_sensor_ok = app.sps_ok;
    app.ui.sensors_failed = (app.data.probe_count > 0);
    live = app.data;
    if (xTaskCreate(sensor_task, "sensors", 4096, NULL, 3, NULL) != pdPASS) {
        ESP_LOGE("APP", "could not start the sensor task");
        return;
    }

    uint32_t last_ms = now_ms(), next_draw_ms = last_ms;
    bool dirty = true;
    while (1) {
        /* sleep until a button arrives or the next frame is due, whichever comes first */
        uint32_t t = now_ms();
        uint32_t wait_ms = (next_draw_ms > t) ? next_draw_ms - t : 0;
        if (wait_ms > 50) wait_ms = 50;
        button_id_t b;
        if (xQueueReceive(button_queue, &b, pdMS_TO_TICKS(wait_ms)) == pdTRUE) {
            ui_result_t r = ui_handle_button(&app.ui, b);
            apply_result(r);
            dirty |= r.redraw;
        }

        t = now_ms();
        ui_result_t r = ui_tick(&app.ui, t - last_ms);
        last_ms = t;
        apply_result(r);
        dirty |= r.redraw;

        /* first CO2 reading leaves the warm-up screen */
        if (!app.first_co2_seen) {
            xSemaphoreTake(data_lock, portMAX_DELAY);
            bool have_co2 = app.data.have_co2;
            xSemaphoreGive(data_lock);
            if (have_co2) {
                app.first_co2_seen = true;
                r = ui_notify_co2_ready(&app.ui);
                apply_result(r);
                dirty |= r.redraw;
            }
        }

        uint32_t interval = screens_animation_interval_ms(app.ui.screen);
        t = now_ms();
        if (t >= next_draw_ms && (dirty || interval)) {
            redraw(t);
            /* schedule from the frame START so the rate does not depend on how long the flush took */
            next_draw_ms = interval ? t + interval : t + 50;
            dirty = false;
        } else if (dirty && t < next_draw_ms) {
            /* a button press wants a redraw now: do not make it wait for the animation timer */
            redraw(t);
            dirty = false;
            next_draw_ms = t + (interval ? interval : 50);
        }
    }
}
