#pragma once

/*
 * Small drawing toolkit on top of the OLED framebuffer (fb[page * 128 + x], bit 0 = top row of the
 * page). Mirrors the helpers in tools/ui-mockup/core.js and soft.js so screens port one to one.
 */

#include <stdbool.h>
#include <stdint.h>

/* Characters outside ASCII, as string pieces: "72.1" GFX_DEG "F"  ->  72.1 degrees F */
#define GFX_DEG "\x01"
#define GFX_MU  "\x02"

typedef enum {
    GFX_TEXT_NORMAL,   /* light pixels */
    GFX_TEXT_DARK,     /* dark pixels, for drawing on a filled bar */
    GFX_TEXT_TAG,      /* a rounded light tag behind dark text */
} gfx_text_style_t;

typedef enum { GFX_ICON_CHECK, GFX_ICON_CROSS, GFX_ICON_WARN, GFX_ICON_DROP, GFX_ICON_THERM,
               GFX_ICON_FAN, GFX_ICON_SUN, GFX_ICON_COUNT } gfx_icon_t;

void gfx_clear(uint8_t *fb);
void gfx_px(uint8_t *fb, int x, int y, bool on);
void gfx_fill_rect(uint8_t *fb, int x, int y, int w, int h, bool on);
void gfx_line(uint8_t *fb, int x0, int y0, int x1, int y1);
void gfx_circle(uint8_t *fb, int cx, int cy, int r);
void gfx_disc(uint8_t *fb, int cx, int cy, int r);
void gfx_rfill(uint8_t *fb, int x, int y, int w, int h);                 /* solid, rounded corners */
void gfx_wave(uint8_t *fb, int x0, int x1, int y, float amp, float wavelength, float phase);
void gfx_pill(uint8_t *fb, int x, int y, int w, int h, float fraction);  /* capsule progress bar */

int gfx_text_width(const char *s, int scale);
void gfx_text(uint8_t *fb, int x, int y, const char *s, int scale, gfx_text_style_t style);
void gfx_text_center(uint8_t *fb, int y, const char *s, int scale);
void gfx_text_right(uint8_t *fb, int x_right, int y, const char *s, int scale);

void gfx_icon(uint8_t *fb, gfx_icon_t icon, int x, int y, int scale);

/* Animated hourglass, 9 wide x 13 tall. progress 0..1 = how much sand has run down; frame makes the stream flicker. */
void gfx_hourglass(uint8_t *fb, int x, int y, float progress, int frame);
