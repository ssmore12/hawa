#include "screens.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "oled.h"
#include "oled_gfx.h"
#include "units.h"

#define FB_W OLED_WIDTH

static const char *const MENU_NAMES[MENU_COUNT] = {
    "Check VOC", "Units", "Brightness", "Screen timeout", "CO2 auto-cal",
    "Calibrate CO2", "Clean fan now", "Display off", "About",
};
static const char *const TIMEOUT_NAMES[TIMEOUT_COUNT] = {"off", "1 min", "5 min"};

/* ---- shared helpers (same look as the mockup) ---- */

static void header(uint8_t *fb, const char *title) {
    gfx_text(fb, 0, 0, title, 1, GFX_TEXT_NORMAL);
    gfx_wave(fb, 0, 127, 9, 1, 18, 0);
}

static void cursor(uint8_t *fb, int x, int y, uint32_t now_ms) {   /* a ">" that nudges */
    int nudge = ((int)(now_ms * 2.5f / 1000.0f) % 2) * 2;
    gfx_text(fb, x + nudge, y, ">", 1, GFX_TEXT_NORMAL);
}

static void choices(uint8_t *fb, uint32_t now_ms, const char *a, const char *b, int selected, int y) {
    gfx_text(fb, 24, y, a, 1, GFX_TEXT_NORMAL);
    gfx_text(fb, 80, y, b, 1, GFX_TEXT_NORMAL);
    cursor(fb, (selected ? 80 : 24) - 10, y, now_ms);
}

static void radio(uint8_t *fb, int x, int y, bool on) {
    gfx_circle(fb, x + 3, y + 3, 3);
    if (on) gfx_disc(fb, x + 3, y + 3, 1);
}

static void text_fmt(uint8_t *fb, int x, int y, int scale, const char *fmt, ...) __attribute__((format(printf, 5, 6)));
static void text_fmt(uint8_t *fb, int x, int y, int scale, const char *fmt, ...) {
    char buf[32];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    gfx_text(fb, x, y, buf, scale, GFX_TEXT_NORMAL);
}

/* ---- boot ---- */

static void draw_splash(uint8_t *fb, uint32_t now_ms) {
    float t = (float)now_ms / 1000.0f;
    for (int i = 0; i < 38; i++) {
        int y0 = 3 + (i * 37) % 58;
        float speed = 28.0f + (float)((i * 53) % 60);
        float x = fmodf(t * speed + (float)((i * 71) % 160), 150.0f) - 10.0f;
        int y = y0 + (int)lroundf(3.0f * sinf(x / 9.0f + (float)i));
        int size = (i % 5 == 0) ? 2 : 1;
        gfx_fill_rect(fb, (int)lroundf(x), y, size, size, true);
        for (int k = 1; k <= 3; k++) {
            if (k < 3 || (i % 2)) {
                gfx_px(fb, (int)lroundf(x - (float)k * speed / 22.0f), y, true);
            }
        }
    }
    if (t >= 0.4f) {   /* the whole word appears at once, then the letters bob */
        int x0 = (FB_W - gfx_text_width("HAWA", 3)) / 2;
        for (int i = 0; i < 4; i++) {
            int bob = (int)lroundf(2.2f * sinf(t * 3.14159265f + (float)i * 0.9f));
            int lx = x0 + i * 18, ly = 20 + bob;
            gfx_fill_rect(fb, lx - 2, ly - 2, 19, 25, false);   /* clear a halo so dots do not touch the letter */
            char letter[2] = {"HAWA"[i], 0};
            gfx_text(fb, lx, ly, letter, 3, GFX_TEXT_NORMAL);
        }
    }
}

static void draw_probe(uint8_t *fb, const ui_state_t *ui, const screen_data_t *d, uint32_t now_ms) {
    header(fb, "Sensor problems");
    if (d->probe_count <= 2) {
        for (int i = 0; i < d->probe_count; i++) {
            int y = 14 + i * 20;
            gfx_icon(fb, GFX_ICON_CROSS, 0, y, 1);
            gfx_text(fb, 11, y, d->probe[i].name, 1, GFX_TEXT_NORMAL);
            gfx_text(fb, 11, y + 10, d->probe[i].reason, 1, GFX_TEXT_NORMAL);
        }
    } else {   /* three or four: one compact line each */
        for (int i = 0; i < d->probe_count; i++) {
            int y = 13 + i * 10;
            gfx_icon(fb, GFX_ICON_CROSS, 0, y, 1);
            char line[24];
            snprintf(line, sizeof(line), "%s: %.12s", d->probe[i].name, d->probe[i].reason);
            gfx_text(fb, 11, y, line, 1, GFX_TEXT_NORMAL);
        }
    }
    choices(fb, now_ms, "Retry", "Skip", ui->cursor, 56);
}

static float fraction_of(uint32_t part, uint32_t whole) {
    return whole ? (float)part / (float)whole : 0.0f;
}

/* ---- home ---- */

/* The sensor still answers but sends nothing new: keep the old numbers and say how old they are. */
static void stale_banner(uint8_t *fb, const ui_state_t *ui, const screen_data_t *d) {
    bool co2 = d->have_co2 && d->co2_age_s > SCREENS_STALE_S;
    bool pm = d->have_pm && d->pm_age_s > SCREENS_STALE_S && ui->boot_ms >= UI_PM_WARMUP_MS;
    if (!co2 && !pm) return;
    uint32_t age = co2 ? d->co2_age_s : 0;
    if (pm && d->pm_age_s > age) age = d->pm_age_s;
    char when[12], buf[32];
    if (age < 100) snprintf(when, sizeof(when), "%lus", (unsigned long)age);
    else if (age < 6000) snprintf(when, sizeof(when), "%lum", (unsigned long)(age / 60));
    else snprintf(when, sizeof(when), "%luh", (unsigned long)(age / 3600 > 999 ? 999 : age / 3600));
    snprintf(buf, sizeof(buf), "NO NEW %s %s", co2 && pm ? "DATA" : (co2 ? "CO2" : "PM2.5"), when);
    gfx_rfill(fb, 1, 0, 126, 10);
    gfx_text(fb, (FB_W - gfx_text_width(buf, 1)) / 2, 1, buf, 1, GFX_TEXT_DARK);
}

static void draw_home(uint8_t *fb, const ui_state_t *ui, const screen_data_t *d, uint32_t now_ms) {
    char buf[24];
    gfx_text(fb, 2, 1, "CO2", 1, GFX_TEXT_NORMAL);
    gfx_text(fb, 74, 1, "PM2.5", 1, GFX_TEXT_NORMAL);

    if (d->have_co2) snprintf(buf, sizeof(buf), "%u", d->co2_ppm); else snprintf(buf, sizeof(buf), "---");
    gfx_text(fb, 2, 12, buf, 2, GFX_TEXT_NORMAL);
    gfx_text(fb, gfx_text_width(buf, 2) + 6, 19, "ppm", 1, GFX_TEXT_NORMAL);

    /* While the SPS30 fan settles (first readings are not trustworthy) show a 30 s hourglass countdown;
     * "---" means the sensor has no data at all. */
    if (d->pm_sensor_ok && ui->boot_ms < UI_PM_WARMUP_MS) {
        uint32_t left_s = (UI_PM_WARMUP_MS - ui->boot_ms + 999) / 1000;
        gfx_hourglass(fb, 74, 11, fraction_of(ui->boot_ms, UI_PM_WARMUP_MS), (int)(now_ms / 300));
        snprintf(buf, sizeof(buf), "%lus", (unsigned long)left_s);
        gfx_text(fb, 74 + 9 + 5, 12, buf, 2, GFX_TEXT_NORMAL);
    } else {
        if (d->have_pm) snprintf(buf, sizeof(buf), "%.1f", d->pm2_5); else snprintf(buf, sizeof(buf), "---");
        gfx_text(fb, 74, 12, buf, 2, GFX_TEXT_NORMAL);
        gfx_text(fb, 74 + gfx_text_width(buf, 2) + 4, 19, GFX_MU "g", 1, GFX_TEXT_NORMAL);
    }

    gfx_wave(fb, 0, 127, 35, 2, 40, (float)now_ms / 1000.0f * 0.9f);

    const ui_settings_t *s = &ui->settings;
    if (d->have_env) {
        float t = s->temp_c ? d->temp_c : units_c_to_f(d->temp_c);
        snprintf(buf, sizeof(buf), "%.1f" GFX_DEG "%c", t, s->temp_c ? 'C' : 'F');
    } else {
        snprintf(buf, sizeof(buf), "---");
    }
    gfx_text(fb, 2, 45, buf, 1, GFX_TEXT_NORMAL);
    if (d->have_env) snprintf(buf, sizeof(buf), "%.0f%%", d->rh_percent); else snprintf(buf, sizeof(buf), "---");
    gfx_text_center(fb, 45, buf, 1);
    if (!d->have_pressure) snprintf(buf, sizeof(buf), "---");
    else if (s->pressure_inhg) snprintf(buf, sizeof(buf), "%.2finHg", d->pressure_pa * 0.0002953f);
    else snprintf(buf, sizeof(buf), "%.0fhPa", d->pressure_pa / 100.0f);
    gfx_text_right(fb, 126, 45, buf, 1);
    stale_banner(fb, ui, d);
}

/* ---- menu and settings ---- */

static void draw_menu(uint8_t *fb, const ui_state_t *ui, uint32_t now_ms) {
    header(fb, "Menu");
    const ui_settings_t *s = &ui->settings;
    int top = ui->cursor - 2;
    if (top > MENU_COUNT - 5) top = MENU_COUNT - 5;
    if (top < 0) top = 0;
    for (int i = 0; i < 5; i++) {
        int idx = top + i, y = 13 + i * 10;
        if (idx == ui->cursor) cursor(fb, 0, y, now_ms);
        gfx_text(fb, 10, y, MENU_NAMES[idx], 1, GFX_TEXT_NORMAL);
        const char *value = NULL;
        switch ((menu_item_t)idx) {
        case MENU_TIMEOUT: value = TIMEOUT_NAMES[s->timeout]; break;
        case MENU_ASC:     value = s->asc_on ? "on" : "off"; break;
        default: break;
        }
        if (value) gfx_text_right(fb, 127, y, value, 1);
    }
}

static void draw_units(uint8_t *fb, const ui_state_t *ui, uint32_t now_ms) {
    const ui_settings_t *s = &ui->settings;
    header(fb, "Units");
    static const int cursor_x[4] = {0, 0, 0, 48}, cursor_y[4] = {13, 24, 53, 53};
    cursor(fb, cursor_x[ui->cursor], cursor_y[ui->cursor], now_ms);
    radio(fb, 10, 13, !s->temp_c);
    gfx_text(fb, 22, 13, "Fahrenheit (F)", 1, GFX_TEXT_NORMAL);
    radio(fb, 10, 24, s->temp_c);
    gfx_text(fb, 22, 24, "Celsius (C)", 1, GFX_TEXT_NORMAL);
    gfx_wave(fb, 0, 127, 36, 1, 18, 0);
    gfx_text(fb, 0, 41, "Pressure", 1, GFX_TEXT_NORMAL);
    radio(fb, 10, 53, !s->pressure_inhg);
    gfx_text(fb, 20, 53, "hPa", 1, GFX_TEXT_NORMAL);
    radio(fb, 58, 53, s->pressure_inhg);
    gfx_text(fb, 68, 53, "inHg", 1, GFX_TEXT_NORMAL);
}

static void draw_bright(uint8_t *fb, const ui_state_t *ui) {
    header(fb, "Brightness");
    char buf[8];
    snprintf(buf, sizeof(buf), "%u%%", ui->settings.brightness * 10);
    gfx_text_center(fb, 17, buf, 2);
    gfx_icon(fb, GFX_ICON_SUN, 0, 41, 1);
    gfx_icon(fb, GFX_ICON_SUN, 110, 36, 2);
    int x = 14 + ui->settings.brightness * 9;
    gfx_line(fb, 14, 44, 104, 44);
    gfx_fill_rect(fb, 14, 43, x - 14, 3, true);
    gfx_disc(fb, x, 44, 5);
}

static void draw_calib(uint8_t *fb, const ui_state_t *ui, uint32_t now_ms) {
    header(fb, "Calibrate CO2");
    gfx_text(fb, 0, 14, "Take it outside for", 1, GFX_TEXT_NORMAL);
    gfx_text(fb, 0, 24, "3+ minutes first.", 1, GFX_TEXT_NORMAL);
    gfx_text(fb, 0, 36, "Sets CO2 to 420 ppm", 1, GFX_TEXT_NORMAL);
    choices(fb, now_ms, "Cancel", "Start", ui->cursor, 54);
}

static void draw_about(uint8_t *fb) {
    header(fb, "About");
    uint32_t up_s = (uint32_t)(esp_timer_get_time() / 1000000);
    gfx_text(fb, 0, 13, "Hawa v0.1.0", 1, GFX_TEXT_NORMAL);
    text_fmt(fb, 0, 23, 1, "ESP32-S3 IDF %.6s", esp_get_idf_version());
    gfx_text(fb, 0, 33, "SCD41 BME680 SPS30", 1, GFX_TEXT_NORMAL);
    text_fmt(fb, 0, 43, 1, "Uptime %luh %lum", (unsigned long)(up_s / 3600), (unsigned long)(up_s / 60 % 60));
    text_fmt(fb, 0, 53, 1, "Heap %u KB free", (unsigned)(esp_get_free_heap_size() / 1024));
}

/* ---- timed states ---- */

static void time_left(char *buf, size_t len, uint32_t total_ms, uint32_t elapsed_ms) {
    uint32_t left = (elapsed_ms >= total_ms) ? 0 : (total_ms - elapsed_ms + 999) / 1000;
    snprintf(buf, len, "%lu:%02lu", (unsigned long)(left / 60), (unsigned long)(left % 60));
}

static void draw_warm_co2(uint8_t *fb, const ui_state_t *ui) {
    header(fb, "Hawa");
    gfx_text_center(fb, 16, "Taking a breath...", 1);
    gfx_text_center(fb, 30, "First CO2 in ~5 s", 1);
    float f = fraction_of(ui->screen_ms, 5000);
    gfx_pill(fb, 2, 46, 124, 10, f > 0.95f ? 0.95f : f);
}

static void draw_fan(uint8_t *fb, const ui_state_t *ui) {
    header(fb, "Particles");
    gfx_icon(fb, GFX_ICON_FAN, 59, 14, 1);
    gfx_text_center(fb, 28, "Cleaning fan", 1);
    char buf[16];
    uint32_t left = ui->screen_ms >= UI_FAN_CLEAN_MS ? 0 : (UI_FAN_CLEAN_MS - ui->screen_ms + 999) / 1000;
    snprintf(buf, sizeof(buf), "%lu s left", (unsigned long)left);
    gfx_text_center(fb, 38, buf, 1);
    gfx_pill(fb, 2, 50, 124, 9, fraction_of(ui->screen_ms, UI_FAN_CLEAN_MS));
}

static void draw_calibrating(uint8_t *fb, const ui_state_t *ui) {
    header(fb, "Calibrate CO2");
    gfx_text_center(fb, 13, "Calibrating...", 1);
    char buf[8];
    time_left(buf, sizeof(buf), UI_RECAL_MS, ui->screen_ms);
    gfx_text_center(fb, 23, buf, 3);
    gfx_text_center(fb, 46, "Stay outside", 1);
    gfx_pill(fb, 2, 56, 124, 7, fraction_of(ui->screen_ms, UI_RECAL_MS));
}

/* ---- sensor problems while running ---- */

static void draw_err_sensor(uint8_t *fb, const ui_state_t *ui, const screen_data_t *d) {
    static const char *const names[SENSOR_COUNT] = {"SCD41", "BME680", "SPS30"};
    gfx_icon(fb, GFX_ICON_WARN, 0, 0, 1);
    text_fmt(fb, 14, 1, 1, "%s error", names[ui->fault_sensor]);
    gfx_wave(fb, 0, 127, 10, 1, 18, 0);
    gfx_text(fb, 0, 14, "Not responding", 1, GFX_TEXT_NORMAL);
    int left = d->retry_s[ui->fault_sensor];
    if (left > 0) text_fmt(fb, 0, 24, 1, "Retrying in %d s...", left);
    else gfx_text(fb, 0, 24, "Retrying...", 1, GFX_TEXT_NORMAL);
    gfx_text(fb, 0, 40, "Check wiring:", 1, GFX_TEXT_NORMAL);
    gfx_text(fb, 0, 50, "SDA=GPIO4 SCL=GPIO5", 1, GFX_TEXT_NORMAL);
}

static void draw_no_sensors(uint8_t *fb, const ui_state_t *ui, uint32_t now_ms) {
    gfx_icon(fb, GFX_ICON_WARN, 59, 2, 1);
    gfx_text_center(fb, 15, "No sensors found", 1);
    gfx_text_center(fb, 29, "Check power", 1);
    gfx_text_center(fb, 39, "and wires", 1);
    choices(fb, now_ms, "Retry", "Skip", ui->cursor, 56);
}

/* ---- Check VOC ---- */

static void draw_voc_warm(uint8_t *fb, const ui_state_t *ui, uint32_t now_ms) {
    header(fb, "Check VOC");
    char buf[16];
    time_left(buf, sizeof(buf), UI_VOC_WARM_MS, ui->screen_ms);
    gfx_text_right(fb, 127, 0, buf, 1);

    float breath = sinf((float)(now_ms % 4000) / 4000.0f * 2.0f * 3.14159265f);   /* one breath every 4 s */
    int r = 10 + (int)lroundf(4.0f * breath);
    gfx_circle(fb, 22, 32, r);
    gfx_disc(fb, 22, 32, r > 7 ? r - 5 : 2);

    gfx_text(fb, 48, 20, "Warming up", 1, GFX_TEXT_NORMAL);
    gfx_text(fb, 48, 31, "Keep me in", 1, GFX_TEXT_NORMAL);
    gfx_text(fb, 48, 41, "clean air", 1, GFX_TEXT_NORMAL);
    gfx_text(fb, 58, 56, "Cancel", 1, GFX_TEXT_NORMAL);
    cursor(fb, 48, 56, now_ms);
}

#define VOC_SAME_BAND 0.2f     /* within about 13-15 % of the baseline resistance counts as the same air */
#define VOC_GRACE_MS  5000     /* the first live reading can take a moment; do not call it a fault yet */

static void draw_voc_live(uint8_t *fb, const ui_state_t *ui, const screen_data_t *d, uint32_t now_ms) {
    header(fb, "Check VOC");
    float level = d->have_voc ? d->voc_level : 0.0f;

    /* the wave is the baseline; the bubble rises above it for more VOCs and sinks for fewer */
    gfx_wave(fb, 0, 43, 32, 1, 18, (float)(now_ms % 4000) / 4000.0f * 2.0f * 3.14159265f);
    int y = 32 - (int)lroundf(level * 14.0f);
    gfx_fill_rect(fb, 15, y - 6, 13, 13, false);
    gfx_circle(fb, 21, y, 5);
    gfx_disc(fb, 21, y, 2);

    const char *big, *small;
    if (!d->have_voc) {
        bool fault = ui->screen_ms > VOC_GRACE_MS;
        big = fault ? "No" : "...";
        small = fault ? "reading" : "";
    } else if (ui->screen_ms < ui->notice_until_ms) {
        big = "New"; small = "baseline";
    } else if (level > VOC_SAME_BAND) {
        big = "More"; small = "VOCs";
    } else if (level < -VOC_SAME_BAND) {
        big = "Fewer"; small = "VOCs";
    } else {
        big = "Same"; small = "air";
    }
    gfx_text(fb, 52, 16, big, 2, GFX_TEXT_NORMAL);
    gfx_text(fb, 52, 35, small, 1, GFX_TEXT_NORMAL);
    choices(fb, now_ms, "Reset", "Done", ui->cursor, 56);
}

/* Travel back and forth between 0 and range at px_per_s. */
static int bounce(uint32_t now_ms, int px_per_s, int range) {
    int p = (int)((uint64_t)now_ms * (uint64_t)px_per_s / 1000 % (uint64_t)(2 * range));
    return p > range ? 2 * range - p : p;
}

/* Sleep: "Hawa" drifts around like the DVD logo, which also spreads the wear over the whole OLED. */
static void draw_sleep(uint8_t *fb, uint32_t now_ms) {
    int x = bounce(now_ms, 12, FB_W - gfx_text_width("Hawa", 2));
    int y = bounce(now_ms, 9, OLED_HEIGHT - 7 * 2);
    gfx_text(fb, x, y, "Hawa", 2, GFX_TEXT_NORMAL);
}

/* ---- entry points ---- */

void screens_draw(uint8_t *fb, const ui_state_t *ui, const screen_data_t *data, uint32_t now_ms) {
    gfx_clear(fb);
    switch (ui->screen) {
    case SCR_SPLASH:      draw_splash(fb, ui->screen_ms); break;
    case SCR_PROBE:       draw_probe(fb, ui, data, now_ms); break;
    case SCR_NO_SENSORS:  draw_no_sensors(fb, ui, now_ms); break;
    case SCR_ERR_SENSOR:  draw_err_sensor(fb, ui, data); break;
    case SCR_WARM_CO2:    draw_warm_co2(fb, ui); break;
    case SCR_HOME:        draw_home(fb, ui, data, now_ms); break;
    case SCR_MENU:        draw_menu(fb, ui, now_ms); break;
    case SCR_UNITS:       draw_units(fb, ui, now_ms); break;
    case SCR_BRIGHT:      draw_bright(fb, ui); break;
    case SCR_CALIB:       draw_calib(fb, ui, now_ms); break;
    case SCR_CALIBRATING: draw_calibrating(fb, ui); break;
    case SCR_FAN:         draw_fan(fb, ui); break;
    case SCR_VOC_WARM:    draw_voc_warm(fb, ui, now_ms); break;
    case SCR_VOC_LIVE:    draw_voc_live(fb, ui, data, now_ms); break;
    case SCR_ABOUT:       draw_about(fb); break;
    case SCR_SLEEP:       draw_sleep(fb, now_ms); break;
    case SCR_DISPLAY_OFF: break;   /* the panel is off; leave a blank frame for the moment it wakes */
    default: break;
    }
}

uint32_t screens_animation_interval_ms(screen_t screen) {
    switch (screen) {
    case SCR_SLEEP:                       return 40;    /* slow drift, 1 px at a time; few pages change */
    case SCR_SPLASH:                      return 40;    /* particles: smooth motion */
    case SCR_VOC_WARM: case SCR_VOC_LIVE: return 100;   /* breathing bubble, moving wave */
    case SCR_HOME:                        return 100;   /* wave and hourglass; only a few pages change */
    case SCR_MENU: case SCR_UNITS: case SCR_CALIB: case SCR_PROBE: case SCR_NO_SENSORS:
                                          return 200;   /* the nudging > cursor */
    case SCR_WARM_CO2: case SCR_FAN: case SCR_CALIBRATING: case SCR_ERR_SENSOR:
                                          return 250;   /* progress bars and countdowns */
    default:                              return 0;
    }
}
