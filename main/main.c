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
#include "voc.h"
#include "sensor_health.h"
#include "screens.h"

#define SENSOR_PERIOD_MS 1000
#define OLED_I2C_SPEED_HZ 400000
#define SLEEP_CONTRAST 10       /* out of 255; the lowest brightness setting is 25 */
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
    bool oled_ok;

    /* used with sensor_lock held once the sensor task runs */
    health_t health[SENSOR_COUNT];
    uint32_t last_co2_ms, last_pm_ms;     /* last good reading */
    uint32_t scd_start_ms, sps_start_ms;  /* last (re)start */

    bool first_co2_seen;

    /* Check VOC requests from the UI to the sensor task (guarded by data_lock) */
    bool voc_wanted;      /* the gas heater should be on */
    bool voc_baseline;    /* take the next reading as the baseline */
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
    /* Only leave a request here; the sensor task does the I2C work and retries if a write fails. */
    case UI_ACT_VOC_START:
    case UI_ACT_VOC_STOP:
        xSemaphoreTake(data_lock, portMAX_DELAY);
        app.voc_wanted = (r.action == UI_ACT_VOC_START);
        app.voc_baseline = false;
        xSemaphoreGive(data_lock);
        break;
    case UI_ACT_VOC_BASELINE:
        xSemaphoreTake(data_lock, portMAX_DELAY);
        app.voc_baseline = true;
        xSemaphoreGive(data_lock);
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
        xSemaphoreTake(sensor_lock, portMAX_DELAY);
        err = app.health[SENSOR_SPS30].faulted ? ESP_ERR_INVALID_STATE : sps30_start_fan_cleaning(app.sps);
        xSemaphoreGive(sensor_lock);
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
        app.scd_start_ms = now_ms();   /* give it time to deliver again before calling it stuck */
        xSemaphoreGive(sensor_lock);
        break;
    }
    case UI_ACT_SLEEP:   /* the panel stays on, dimmed, while the word "Hawa" bounces around */
        if (app.oled_ok) err = oled_set_contrast(app.oled, SLEEP_CONTRAST);
        break;
    case UI_ACT_DISPLAY_OFF:
        if (app.oled_ok) err = oled_set_power(app.oled, false);
        break;
    case UI_ACT_WAKE:
        if (!app.oled_ok) break;
        for (int i = 0; i < 3; i++) {   /* one lost command must not leave the panel dark */
            err = oled_set_power(app.oled, true);
            if (err == ESP_OK) break;
        }
        if (err == ESP_OK) err = oled_set_contrast(app.oled, (uint8_t)(s->brightness * 25));
        break;
    }
    if (err != ESP_OK) {
        ESP_LOGE("UI", "action %d failed: %s", (int)r.action, esp_err_to_name(err));
    }
}

/* ---- sensors: poll once per SENSOR_PERIOD_MS, update app.data ---- */

/* Bring the gas heater in line with what the UI asked for. Runs every poll, so a failed write is retried. */
static void voc_apply_requests(voc_t *voc) {
    xSemaphoreTake(data_lock, portMAX_DELAY);
    bool wanted = app.voc_wanted, baseline = app.voc_baseline;
    app.voc_baseline = false;
    xSemaphoreGive(data_lock);

    if (app.bme.gas_enabled != wanted) {
        esp_err_t err = bme680_set_gas_enabled(&app.bme, wanted);
        if (err == ESP_OK) {
            ESP_LOGI("VOC", "gas heater %s", wanted ? "on" : "off");
        } else {
            ESP_LOGE("VOC", "gas heater %s failed, will retry: %s", wanted ? "on" : "off", esp_err_to_name(err));
        }
    }
    if (!wanted) voc_reset(voc);
    if (baseline) voc_request_baseline(voc);
}

/* (Re)start one sensor from scratch: used at boot, after a fault, and when it stops delivering data. */
static esp_err_t sensor_start(sensor_id_t id) {
    esp_err_t err = ESP_FAIL;
    switch (id) {
    case SENSOR_SCD41:
        err = scd41_restart(app.scd);
        app.scd_start_ms = now_ms();
        break;
    case SENSOR_BME680:
        err = bme680_init(&app.bme, app.bme_dev);
        break;
    case SENSOR_SPS30:
        (void)sps30_stop_measurement(app.sps);   /* start only works from idle; fails harmlessly if already idle */
        vTaskDelay(pdMS_TO_TICKS(50));
        err = sps30_start_measurement(app.sps);
        app.sps_start_ms = now_ms();
        break;
    default:
        break;
    }
    return err;
}

/* True if the sensor should be read in this poll. Restarts a broken one when its retry is due. */
static bool sensor_due(sensor_id_t id) {
    health_t *h = &app.health[id];
    switch (health_next(h)) {
    case HEALTH_READ:
        return true;
    case HEALTH_RETRY: {
        esp_err_t err = sensor_start(id);
        health_retry_done(h, err == ESP_OK);
        ESP_LOGW("SENSOR", "restart of sensor %d: %s", (int)id, esp_err_to_name(err));
        return err == ESP_OK;
    }
    default:
        return false;
    }
}

static esp_err_t poll_bme680(screen_data_t *d) {
    static voc_t voc;
    d->have_voc = false;
    voc_apply_requests(&voc);

    bme680_data_t bme;
    esp_err_t err = bme680_read(&app.bme, &bme);
    if (err != ESP_OK) return err;

    d->have_pressure = true;
    d->pressure_pa = (float)bme.pressure_pa;
    ESP_LOGI("BME680", "Temp=%.2f °F, Pressure: %.1f hPa", units_c_to_f(bme.temp_c), (double)bme.pressure_pa / 100.0);
    if (bme.gas_valid) {
        voc_update(&voc, bme.gas_ohms);
        d->have_voc = voc_level(&voc, &d->voc_level);
        ESP_LOGI("VOC", "gas=%u ohm, baseline=%.0f, level=%.2f", (unsigned)bme.gas_ohms,
                 voc.baseline_ohms, d->have_voc ? d->voc_level : 0.0f);
    }
    return ESP_OK;
}

static esp_err_t poll_sps30(screen_data_t *d) {
    bool ready = false;
    esp_err_t err = sps30_data_ready(app.sps, &ready);
    if (err != ESP_OK || !ready) return err;

    sps30_data_t pm;
    err = sps30_read_measurement(app.sps, &pm);
    if (err != ESP_OK) return err;
    d->have_pm = true;
    d->pm2_5 = pm.pm2_5;
    app.last_pm_ms = now_ms();
    ESP_LOGI("SPS30", "PM1.0=%.1f PM2.5=%.1f PM4=%.1f PM10=%.1f ug/m3, size=%.2f um",
             pm.pm1_0, pm.pm2_5, pm.pm4_0, pm.pm10, pm.typical_size_um);
    return ESP_OK;
}

static esp_err_t poll_scd41(screen_data_t *d) {
    bool ready = false;
    esp_err_t err = scd41_data_ready(app.scd, &ready);
    if (err != ESP_OK || !ready) return err;

    uint16_t co2_raw, temp_raw, rh_raw;
    err = scd41_read_measurement(app.scd, &co2_raw, &temp_raw, &rh_raw);
    if (err != ESP_OK) return err;
    app.last_co2_ms = now_ms();
    d->have_co2 = true;
    d->co2_ppm = co2_raw;
    d->have_env = true;
    d->temp_c = (float)scd41_temp_c(temp_raw);
    d->rh_percent = (float)scd41_rh_percent(rh_raw);
    ESP_LOGI("SCD41", "CO2=%u ppm, Temp=%.2f °F, RH=%.2f%%", co2_raw, units_c_to_f(d->temp_c), d->rh_percent);
    return ESP_OK;
}

/* Answers, but has delivered nothing since `last_ms` or its last restart: restart it, at most every SCREENS_STALE_S. */
static esp_err_t kick_if_stuck(sensor_id_t id, uint32_t last_ms, uint32_t start_ms) {
    uint32_t t = now_ms();
    if (t - last_ms <= SCREENS_STALE_S * 1000 || t - start_ms <= SCREENS_STALE_S * 1000) return ESP_OK;
    ESP_LOGW("SENSOR", "sensor %d: no new data for %lu s, restarting it", (int)id, (unsigned long)((t - last_ms) / 1000));
    return sensor_start(id);
}

static void poll_sensors(void) {
    static esp_err_t (*const poll[SENSOR_COUNT])(screen_data_t *) = {poll_scd41, poll_bme680, poll_sps30};
    screen_data_t *d = &live;

    for (int id = 0; id < SENSOR_COUNT; id++) {
        if (!sensor_due((sensor_id_t)id)) continue;
        esp_err_t err = poll[id](d);
        if (err == ESP_OK && id == SENSOR_SCD41) err = kick_if_stuck(SENSOR_SCD41, app.last_co2_ms, app.scd_start_ms);
        if (err == ESP_OK && id == SENSOR_SPS30) err = kick_if_stuck(SENSOR_SPS30, app.last_pm_ms, app.sps_start_ms);
        if (err != ESP_OK) ESP_LOGE("SENSOR", "sensor %d failed: %s", id, esp_err_to_name(err));
        health_read_done(&app.health[id], err == ESP_OK);
    }

    d->fault_mask = 0;
    for (int id = 0; id < SENSOR_COUNT; id++) {
        if (app.health[id].faulted) d->fault_mask |= (uint8_t)SENSOR_BIT(id);
        d->retry_s[id] = app.health[id].wait_s;
    }
    /* a broken sensor has no value at all; a merely stale one keeps its last value and its age */
    if (d->fault_mask & SENSOR_BIT(SENSOR_SCD41)) d->have_co2 = d->have_env = false;
    if (d->fault_mask & SENSOR_BIT(SENSOR_BME680)) d->have_pressure = d->have_voc = false;
    if (d->fault_mask & SENSOR_BIT(SENSOR_SPS30)) d->have_pm = false;
    d->pm_sensor_ok = !(d->fault_mask & SENSOR_BIT(SENSOR_SPS30));
    d->co2_age_s = (now_ms() - app.last_co2_ms) / 1000;
    d->pm_age_s = (now_ms() - app.last_pm_ms) / 1000;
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

/* How long the main loop may sleep. Never 0 ticks: this task outranks IDLE, so a loop that does not
 * block starves IDLE and trips the task watchdog. */
#define UI_WAIT_MAX_MS 50
static TickType_t ui_wait_ticks(uint32_t t, uint32_t next_draw_ms, bool frame_due) {
    uint32_t wait_ms = UI_WAIT_MAX_MS;   /* still picture: just wake for buttons and timers */
    if (frame_due) {
        wait_ms = (next_draw_ms > t) ? next_draw_ms - t : 0;
        if (wait_ms > UI_WAIT_MAX_MS) wait_ms = UI_WAIT_MAX_MS;
    }
    TickType_t ticks = pdMS_TO_TICKS(wait_ms);   /* rounds down: under one tick becomes 0 */
    return ticks > 0 ? ticks : 1;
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

    esp_err_t err = sensor_start(SENSOR_SCD41);
    if (err != ESP_OK) {
        ESP_LOGE("SCD41", "restart failed: %s", esp_err_to_name(err));
        health_set_faulted(&app.health[SENSOR_SCD41]);
    }

    uint8_t bme_id;
    err = bme680_read_chip_id(app.bme_dev, &bme_id);
    if (err != ESP_OK) {
        ESP_LOGE("BME680", "Failed to read chip ID: %s", esp_err_to_name(err));
        health_set_faulted(&app.health[SENSOR_BME680]);
    } else {
        ESP_LOGI("BME680", "Chip ID: 0x%02X", bme_id);
        if (sensor_start(SENSOR_BME680) != ESP_OK) {
            ESP_LOGE("BME680", "Failed to initialize BME680");
            health_set_faulted(&app.health[SENSOR_BME680]);
            add_probe_fail("BME680", "Garbled reply");
        }
    }

    uint8_t sps_major, sps_minor;
    err = sps30_read_version(app.sps, &sps_major, &sps_minor);
    if (err == ESP_OK) {
        ESP_LOGI("SPS30", "firmware %u.%u", sps_major, sps_minor);
        if (sensor_start(SENSOR_SPS30) != ESP_OK) {
            health_set_faulted(&app.health[SENSOR_SPS30]);
            add_probe_fail("SPS30", "Won't start");
        }
    } else {
        ESP_LOGE("SPS30", "version read failed: %s", esp_err_to_name(err));   /* the boot check already listed it */
        health_set_faulted(&app.health[SENSOR_SPS30]);
    }

    for (int id = 0; id < SENSOR_COUNT; id++) {
        if (app.health[id].faulted) app.data.fault_mask |= (uint8_t)SENSOR_BIT(id);
    }
    app.data.pm_sensor_ok = !app.health[SENSOR_SPS30].faulted;
    ui_set_boot_faults(&app.ui, app.data.fault_mask);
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
        bool animating = screens_animation_interval_ms(app.ui.screen) != 0;
        button_id_t b;
        if (xQueueReceive(button_queue, &b, ui_wait_ticks(t, next_draw_ms, dirty || animating)) == pdTRUE) {
            ui_result_t r = ui_handle_button(&app.ui, b);
            apply_result(r);
            dirty |= r.redraw;
        }

        t = now_ms();
        ui_result_t r = ui_tick(&app.ui, t - last_ms);
        last_ms = t;
        apply_result(r);
        dirty |= r.redraw;

        /* tell the UI what the sensors are doing: first CO2 reading, sensors lost or back */
        xSemaphoreTake(data_lock, portMAX_DELAY);
        bool have_co2 = app.data.have_co2;
        uint8_t faults = app.data.fault_mask;
        xSemaphoreGive(data_lock);
        if (have_co2 && !app.first_co2_seen) {
            app.first_co2_seen = true;
            r = ui_notify_co2_ready(&app.ui);
            apply_result(r);
            dirty |= r.redraw;
        }
        r = ui_notify_faults(&app.ui, faults);
        apply_result(r);
        dirty |= r.redraw;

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
