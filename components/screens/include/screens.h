#pragma once

/*
 * Draws the current UI screen into a framebuffer. The layouts are ports of the chosen designs in
 * tools/ui-mockup (see final.js / options.js). Pure drawing: reads state, never changes it.
 */

#include <stdbool.h>
#include <stdint.h>
#include "ui.h"

#define SCREENS_MAX_PROBE_FAILS 4

typedef struct {
    const char *name;     /* e.g. "SPS30" */
    const char *reason;   /* e.g. "Not answering" */
} screens_probe_fail_t;

/* Latest sensor values. The have_* flags say whether a value is valid yet. */
typedef struct {
    bool have_co2;
    uint16_t co2_ppm;
    bool pm_sensor_ok;    /* the SPS30 started, so its warm-up hourglass is expected */
    bool have_pm;
    float pm2_5;
    bool have_env;        /* SCD41 temperature and humidity */
    float temp_c;
    float rh_percent;
    bool have_pressure;   /* BME680 */
    float pressure_pa;
    int probe_count;
    screens_probe_fail_t probe[SCREENS_MAX_PROBE_FAILS];
} screen_data_t;

void screens_draw(uint8_t *fb, const ui_state_t *ui, const screen_data_t *data, uint32_t now_ms);

/* Minimum time between redraws for screens that animate, or 0 if the screen is static. */
uint32_t screens_animation_interval_ms(screen_t screen);
