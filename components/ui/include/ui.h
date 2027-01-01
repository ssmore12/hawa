#pragma once

/*
 * Menu / screen state machine. Pure logic: no I2C, no drawing, no FreeRTOS, so it can be
 * tested on a PC. It follows the working prototype in tools/ui-mockup/final.js.
 *
 * The caller (main loop) does three things:
 *   1. ui_handle_button(&ui, b)  when a button arrives from the queue
 *   2. ui_tick(&ui, elapsed_ms)  on a regular basis (timed screens, screen timeout)
 *   3. acts on the returned ui_result_t: redraw if .redraw, perform .action if not UI_ACT_NONE
 * Hardware side effects (heater, calibration, fan, contrast) are NOT done here; they are
 * returned as actions so the state machine stays testable.
 */

#include <stdbool.h>
#include <stdint.h>
#include "buttons.h"

#define UI_SPLASH_MS       3000
#define UI_WARM_CO2_MAX_MS 15000   /* give up waiting for the first CO2 reading after this */
#define UI_PM_WARMUP_MS    30000   /* SPS30 is stable 8-30 s after the fan starts; home shows "..." until then */
#define UI_FAN_CLEAN_MS    10000   /* datasheet: 10 s at full speed */
#define UI_VOC_WARM_MS     180000  /* PROVISIONAL: gas heater settling time, to be measured on the bench */
#define UI_VOC_IDLE_MS     600000  /* leave Check VOC after 10 min without a button, so the heater is not left on */
#define UI_NOTICE_MS       1500    /* how long "New baseline" shows after Reset */
#define UI_RECAL_MS        180000  /* SCD41 needs 3 min in the reference air before recalibrating */

/* Sensor faults travel as a bit mask: bit n = sensor n is not answering. */
typedef enum { SENSOR_SCD41, SENSOR_BME680, SENSOR_SPS30, SENSOR_COUNT } sensor_id_t;
#define SENSOR_BIT(id) (1u << (id))
#define SENSOR_ALL     (SENSOR_BIT(SENSOR_COUNT) - 1u)

typedef enum {
    SCR_SPLASH,        /* 3 s, any button skips */
    SCR_PROBE,         /* sensor check, only if a sensor failed: Retry / Skip */
    SCR_NO_SENSORS,    /* none of the sensors answers: Retry / Skip */
    SCR_ERR_SENSOR,    /* one sensor stopped answering while running; OK dismisses */
    SCR_WARM_CO2,      /* "Taking a breath...", waits for the first CO2 reading, then goes Home */
    SCR_HOME,          /* the overview */
    SCR_MENU,
    SCR_UNITS,
    SCR_BRIGHT,
    SCR_CALIB,         /* confirm screen: Cancel / Start */
    SCR_CALIBRATING,   /* forced recalibration running */
    SCR_FAN,           /* SPS30 fan clean running */
    SCR_VOC_WARM,      /* Check VOC: gas heater on, waiting for it to settle */
    SCR_VOC_LIVE,      /* Check VOC: compare with the baseline: Reset / Done */
    SCR_ABOUT,
    SCR_SLEEP,         /* screen timeout: the bouncing word; any button wakes */
    SCR_DISPLAY_OFF,   /* chosen in the menu: panel fully dark; any button wakes */
    SCREEN_COUNT
} screen_t;

typedef enum {
    MENU_VOC, MENU_UNITS, MENU_BRIGHTNESS, MENU_TIMEOUT, MENU_ASC,
    MENU_CALIBRATE, MENU_FAN, MENU_DISPLAY_OFF, MENU_ABOUT,
    MENU_COUNT
} menu_item_t;

typedef enum { TIMEOUT_OFF, TIMEOUT_1MIN, TIMEOUT_5MIN, TIMEOUT_COUNT } timeout_t;

/* Persisted settings (later: saved to NVS). */
typedef struct {
    bool temp_c;          /* false = F, true = C */
    bool pressure_inhg;   /* false = hPa, true = inHg */
    uint8_t brightness;   /* 1..10 */
    timeout_t timeout;
    bool asc_on;          /* SCD41 automatic self-calibration */
} ui_settings_t;

typedef enum {
    UI_ACT_NONE,
    UI_ACT_APPLY_BRIGHTNESS,   /* set OLED contrast from settings.brightness */
    UI_ACT_VOC_START,          /* turn the BME680 gas heater on */
    UI_ACT_VOC_BASELINE,       /* take the current air as the reference */
    UI_ACT_VOC_STOP,           /* turn the gas heater off */
    UI_ACT_APPLY_ASC,          /* SCD41 set automatic self-calibration */
    UI_ACT_SAVE_SETTINGS,      /* write settings to NVS */
    UI_ACT_RETRY_SENSORS,
    UI_ACT_START_FAN_CLEAN,
    UI_ACT_START_FORCED_RECAL, /* the 3-minute wait began (informational) */
    UI_ACT_RUN_FORCED_RECAL,   /* the wait is over: issue the recalibration to the SCD41 */
    UI_ACT_SLEEP,              /* dim the panel */
    UI_ACT_DISPLAY_OFF,        /* turn the panel off */
    UI_ACT_WAKE,               /* panel on, back to settings.brightness */
} ui_action_t;

typedef struct {
    screen_t screen;
    int cursor;               /* row in the current list screen */
    uint32_t screen_ms;       /* time spent on the current screen */
    uint32_t notice_until_ms; /* show the page's short confirmation until screen_ms reaches this */
    uint32_t idle_ms;         /* time since the last button press (screen timeout) */
    uint32_t boot_ms;         /* time since ui_init (drives the particle warm-up bar) */
    bool sensors_failed;      /* set by main after the boot probe */
    uint8_t faults;           /* sensors not answering right now */
    uint8_t faults_acked;     /* ...and already shown to the user, so do not show them again */
    sensor_id_t fault_sensor; /* the one on SCR_ERR_SENSOR */
    ui_settings_t settings;
} ui_state_t;

typedef struct {
    bool redraw;
    ui_action_t action;
} ui_result_t;

void ui_init(ui_state_t *ui, const ui_settings_t *saved);
ui_result_t ui_handle_button(ui_state_t *ui, button_id_t b);
ui_result_t ui_tick(ui_state_t *ui, uint32_t elapsed_ms);

/* Sensor events from main. */
void ui_set_boot_faults(ui_state_t *ui, uint8_t mask);   /* before the splash ends */
ui_result_t ui_notify_faults(ui_state_t *ui, uint8_t mask);   /* call often with the current mask */
ui_result_t ui_notify_co2_ready(ui_state_t *ui);   /* first valid SCD41 reading arrived */
