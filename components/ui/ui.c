#include "ui.h"

#define BRIGHT_MIN 1
#define BRIGHT_MAX 10

static const uint32_t TIMEOUT_MS[TIMEOUT_COUNT] = {0, 60 * 1000, 5 * 60 * 1000};

static ui_result_t go(ui_state_t *ui, screen_t to, int cursor) {
    ui->screen = to;
    ui->cursor = cursor;
    ui->screen_ms = 0;
    ui->notice_until_ms = 0;
    return (ui_result_t){.redraw = true, .action = UI_ACT_NONE};
}

static ui_result_t act(ui_state_t *ui, screen_t to, int cursor, ui_action_t a) {
    ui_result_t r = go(ui, to, cursor);
    r.action = a;
    return r;
}

static int clamp(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

/* up/left = -1, down/right = +1, anything else = 0 */
static int step_of(button_id_t b) {
    if (b == BTN_UP || b == BTN_LEFT) return -1;
    if (b == BTN_DOWN || b == BTN_RIGHT) return 1;
    return 0;
}

void ui_init(ui_state_t *ui, const ui_settings_t *saved) {
    *ui = (ui_state_t){.screen = SCR_SPLASH};
    if (saved) {
        ui->settings = *saved;
    } else {
        ui->settings = (ui_settings_t){.brightness = 7, .timeout = TIMEOUT_1MIN, .asc_on = true};
    }
}

/* Where the splash leads. */
static ui_result_t after_splash(ui_state_t *ui) {
    if (ui->faults == SENSOR_ALL) return go(ui, SCR_NO_SENSORS, 0);
    return go(ui, ui->sensors_failed ? SCR_PROBE : SCR_WARM_CO2, 0);
}

/* One OK press in the menu: open a sub-screen, or change a value in place. */
static ui_result_t menu_ok(ui_state_t *ui) {
    ui_settings_t *s = &ui->settings;
    switch ((menu_item_t)ui->cursor) {
    case MENU_VOC:         return act(ui, SCR_VOC_WARM, 0, UI_ACT_VOC_START);
    case MENU_UNITS:       return go(ui, SCR_UNITS, 0);
    case MENU_BRIGHTNESS:  return go(ui, SCR_BRIGHT, 0);
    case MENU_TIMEOUT:
        s->timeout = (timeout_t)((s->timeout + 1) % TIMEOUT_COUNT);
        return (ui_result_t){.redraw = true, .action = UI_ACT_SAVE_SETTINGS};
    case MENU_ASC:
        s->asc_on = !s->asc_on;
        return (ui_result_t){.redraw = true, .action = UI_ACT_APPLY_ASC};
    case MENU_CALIBRATE:   return go(ui, SCR_CALIB, 0);      /* always starts on the safe choice (Cancel) */
    case MENU_FAN:         return act(ui, SCR_FAN, 0, UI_ACT_START_FAN_CLEAN);
    case MENU_DISPLAY_OFF: return act(ui, SCR_DISPLAY_OFF, 0, UI_ACT_DISPLAY_OFF);
    case MENU_ABOUT:       return go(ui, SCR_ABOUT, 0);
    default:               return (ui_result_t){0};
    }
}

ui_result_t ui_handle_button(ui_state_t *ui, button_id_t b) {
    ui_settings_t *s = &ui->settings;
    ui->idle_ms = 0;

    switch (ui->screen) {
    case SCR_SPLASH:
        return after_splash(ui);

    case SCR_NO_SENSORS:   /* cursor 0 = Retry, 1 = Skip */
        if (b == BTN_OK) {
            if (ui->cursor == 0) return (ui_result_t){.redraw = true, .action = UI_ACT_RETRY_SENSORS};
            ui->faults_acked = ui->faults;
            return go(ui, SCR_HOME, 0);
        }
        if (step_of(b)) { ui->cursor = clamp(ui->cursor + step_of(b), 0, 1); return (ui_result_t){.redraw = true}; }
        return (ui_result_t){0};

    case SCR_ERR_SENSOR:
        if (b != BTN_OK && b != BTN_LEFT) return (ui_result_t){0};
        ui->faults_acked |= (uint8_t)SENSOR_BIT(ui->fault_sensor);
        return go(ui, SCR_HOME, 0);

    case SCR_PROBE:   /* cursor 0 = Retry, 1 = Skip */
        if (b == BTN_OK) {
            return ui->cursor == 0 ? (ui_result_t){.redraw = true, .action = UI_ACT_RETRY_SENSORS}
                                   : go(ui, SCR_WARM_CO2, 0);
        }
        if (step_of(b)) { ui->cursor = clamp(ui->cursor + step_of(b), 0, 1); return (ui_result_t){.redraw = true}; }
        return (ui_result_t){0};

    case SCR_HOME:
        return b == BTN_OK ? go(ui, SCR_MENU, 0) : (ui_result_t){0};

    case SCR_MENU:
        if (b == BTN_LEFT) return go(ui, SCR_HOME, 0);
        if (b == BTN_UP || b == BTN_DOWN) {
            ui->cursor = clamp(ui->cursor + step_of(b), 0, MENU_COUNT - 1);
            return (ui_result_t){.redraw = true};
        }
        return b == BTN_OK ? menu_ok(ui) : (ui_result_t){0};

    case SCR_UNITS:   /* rows: 0 = F, 1 = C, 2 = hPa, 3 = inHg */
        if (b == BTN_LEFT) return act(ui, SCR_MENU, MENU_UNITS, UI_ACT_SAVE_SETTINGS);
        if (b == BTN_UP || b == BTN_DOWN) {
            ui->cursor = clamp(ui->cursor + step_of(b), 0, 3);
            return (ui_result_t){.redraw = true};
        }
        if (b == BTN_OK) {
            if (ui->cursor < 2) s->temp_c = (ui->cursor == 1); else s->pressure_inhg = (ui->cursor == 3);
            return (ui_result_t){.redraw = true};
        }
        return (ui_result_t){0};

    case SCR_BRIGHT:
        if (b == BTN_LEFT || b == BTN_RIGHT) {
            s->brightness = (uint8_t)clamp(s->brightness + step_of(b), BRIGHT_MIN, BRIGHT_MAX);
            return (ui_result_t){.redraw = true, .action = UI_ACT_APPLY_BRIGHTNESS};
        }
        return b == BTN_OK ? act(ui, SCR_MENU, MENU_BRIGHTNESS, UI_ACT_SAVE_SETTINGS) : (ui_result_t){0};

    case SCR_CALIB:   /* cursor 0 = Cancel, 1 = Start */
        if (step_of(b)) { ui->cursor = clamp(ui->cursor + step_of(b), 0, 1); return (ui_result_t){.redraw = true}; }
        if (b == BTN_OK) {
            return ui->cursor == 1 ? act(ui, SCR_CALIBRATING, 0, UI_ACT_START_FORCED_RECAL)
                                   : go(ui, SCR_MENU, MENU_CALIBRATE);
        }
        return (ui_result_t){0};

    case SCR_VOC_WARM:   /* only choice: Cancel */
        return (b == BTN_LEFT || b == BTN_OK) ? act(ui, SCR_MENU, MENU_VOC, UI_ACT_VOC_STOP) : (ui_result_t){0};

    case SCR_VOC_LIVE:   /* cursor 0 = Reset, 1 = Done */
        if (step_of(b)) { ui->cursor = clamp(ui->cursor + step_of(b), 0, 1); return (ui_result_t){.redraw = true}; }
        if (b == BTN_OK) {
            if (ui->cursor == 1) return act(ui, SCR_MENU, MENU_VOC, UI_ACT_VOC_STOP);
            ui->notice_until_ms = ui->screen_ms + UI_NOTICE_MS;   /* "Same air" may not change, so confirm the press */
            return (ui_result_t){.redraw = true, .action = UI_ACT_VOC_BASELINE};
        }
        return (ui_result_t){0};

    case SCR_ABOUT:
        return (b == BTN_LEFT || b == BTN_OK) ? go(ui, SCR_MENU, MENU_ABOUT) : (ui_result_t){0};

    case SCR_SLEEP: case SCR_DISPLAY_OFF:   /* any button wakes */
        return act(ui, SCR_HOME, 0, UI_ACT_WAKE);

    case SCR_WARM_CO2: case SCR_CALIBRATING: case SCR_FAN:
    default:
        return (ui_result_t){0};   /* timed screens ignore buttons */
    }
}

ui_result_t ui_tick(ui_state_t *ui, uint32_t elapsed_ms) {
    ui->screen_ms += elapsed_ms;
    ui->idle_ms += elapsed_ms;
    ui->boot_ms += elapsed_ms;

    switch (ui->screen) {
    case SCR_SPLASH:
        if (ui->screen_ms >= UI_SPLASH_MS) return after_splash(ui);
        break;
    case SCR_WARM_CO2:   /* normally left through ui_notify_co2_ready() */
        if (ui->screen_ms >= UI_WARM_CO2_MAX_MS) return go(ui, SCR_HOME, 0);
        break;
    case SCR_FAN:
        if (ui->screen_ms >= UI_FAN_CLEAN_MS) return go(ui, SCR_MENU, MENU_FAN);
        break;
    case SCR_CALIBRATING:
        if (ui->screen_ms >= UI_RECAL_MS) return act(ui, SCR_MENU, MENU_CALIBRATE, UI_ACT_RUN_FORCED_RECAL);
        break;
    case SCR_VOC_WARM:
        if (ui->screen_ms >= UI_VOC_WARM_MS) {
            ui->idle_ms = 0;   /* the idle limit counts from the start of the live page */
            return act(ui, SCR_VOC_LIVE, 0, UI_ACT_VOC_BASELINE);
        }
        break;
    case SCR_VOC_LIVE:
        if (ui->idle_ms >= UI_VOC_IDLE_MS) return act(ui, SCR_HOME, 0, UI_ACT_VOC_STOP);
        break;
    case SCR_ERR_SENSOR: case SCR_NO_SENSORS:   /* still pictures: let them time out too, to spare the OLED */
    case SCR_HOME: {
        uint32_t limit = TIMEOUT_MS[ui->settings.timeout];
        if (limit && ui->idle_ms >= limit) return act(ui, SCR_SLEEP, 0, UI_ACT_SLEEP);
        break;
    }
    default:
        break;
    }
    return (ui_result_t){0};
}

void ui_set_boot_faults(ui_state_t *ui, uint8_t mask) {
    ui->faults = mask;
    ui->faults_acked = mask;   /* the sensor check page after the splash already reports these */
}

ui_result_t ui_notify_faults(ui_state_t *ui, uint8_t mask) {
    ui->faults = mask;
    ui->faults_acked &= mask;   /* a sensor that came back may be reported again next time */
    uint8_t fresh = mask & (uint8_t)~ui->faults_acked;

    switch (ui->screen) {
    case SCR_HOME:   /* never interrupt the menu or a running job */
        if (!fresh) break;
        if (mask == SENSOR_ALL) return go(ui, SCR_NO_SENSORS, 0);
        ui->fault_sensor = (sensor_id_t)0;
        while (!(fresh & SENSOR_BIT(ui->fault_sensor))) ui->fault_sensor++;
        return go(ui, SCR_ERR_SENSOR, 0);
    case SCR_ERR_SENSOR:
        if (!(mask & SENSOR_BIT(ui->fault_sensor))) return go(ui, SCR_HOME, 0);   /* recovered by itself */
        break;
    case SCR_NO_SENSORS:
        if (mask != SENSOR_ALL) return go(ui, SCR_HOME, 0);
        break;
    case SCR_WARM_CO2:
        if (mask & SENSOR_BIT(SENSOR_SCD41)) return go(ui, SCR_HOME, 0);   /* no point waiting for it */
        break;
    default:
        break;
    }
    return (ui_result_t){0};
}

ui_result_t ui_notify_co2_ready(ui_state_t *ui) {
    if (ui->screen == SCR_WARM_CO2) {
        return go(ui, SCR_HOME, 0);
    }
    return (ui_result_t){0};
}
