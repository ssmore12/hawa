#include "oled_gfx.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "oled.h"
#include "font5x7.h"

/* glyphs for GFX_DEG and GFX_MU, same column format as font5x7 */
static const uint8_t glyph_deg[5] = {0x06, 0x09, 0x09, 0x06, 0x00};
static const uint8_t glyph_mu[5]  = {0x7F, 0x20, 0x20, 0x10, 0x3F};

static const char *const icon_rows[GFX_ICON_COUNT][9] = {
    [GFX_ICON_CHECK] = {".......", "......#", ".....#.", "#...#..", ".#.#...", "..#....", ".......", 0, 0},
    [GFX_ICON_CROSS] = {"#.....#", ".#...#.", "..#.#..", "...#...", "..#.#..", ".#...#.", "#.....#", 0, 0},
    [GFX_ICON_WARN]  = {"....##...", "....##...", "....##...", "....##...", ".........", "....##...", "....##...", 0, 0},
    [GFX_ICON_DROP]  = {"...#...", "...#...", "..###..", "..###..", ".#####.", ".#####.", "#######", ".#####.", "..###.."},
    [GFX_ICON_THERM] = {"..###..", "..#.#..", "..#.#..", "..#.#..", ".#.#.#.", ".#.#.#.", ".#####.", "..###..", 0},
    [GFX_ICON_FAN]   = {".........", ".##...##.", ".###.###.", "..#####..", "...###...", "..#####..", ".###.###.", ".##...##.", "........."},
    [GFX_ICON_SUN]   = {"...#...", "#.###.#", "..###..", "###.###", "..###..", "#.###.#", "...#...", 0, 0},
};

void gfx_clear(uint8_t *fb) {
    memset(fb, 0, OLED_FB_SIZE);
}

void gfx_px(uint8_t *fb, int x, int y, bool on) {
    if (x < 0 || x >= OLED_WIDTH || y < 0 || y >= OLED_HEIGHT) {
        return;
    }
    uint8_t *byte = &fb[(y / 8) * OLED_WIDTH + x];
    if (on) {
        *byte |= (uint8_t)(1 << (y % 8));
    } else {
        *byte &= (uint8_t)~(1 << (y % 8));
    }
}

void gfx_fill_rect(uint8_t *fb, int x, int y, int w, int h, bool on) {
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            gfx_px(fb, x + i, y + j, on);
        }
    }
}

void gfx_line(uint8_t *fb, int x0, int y0, int x1, int y1) {
    int dx = abs(x1 - x0), dy = -abs(y1 - y0);
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    while (true) {
        gfx_px(fb, x0, y0, true);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void gfx_circle(uint8_t *fb, int cx, int cy, int r) {
    for (int dy = -r - 1; dy <= r + 1; dy++) {
        for (int dx = -r - 1; dx <= r + 1; dx++) {
            if (fabsf(sqrtf((float)(dx * dx + dy * dy)) - (float)r) < 0.6f) {
                gfx_px(fb, cx + dx, cy + dy, true);
            }
        }
    }
}

void gfx_disc(uint8_t *fb, int cx, int cy, int r) {
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            if (dx * dx + dy * dy <= r * r) {
                gfx_px(fb, cx + dx, cy + dy, true);
            }
        }
    }
}

void gfx_rfill(uint8_t *fb, int x, int y, int w, int h) {
    gfx_fill_rect(fb, x, y, w, h, true);
    /* knock the four corner pixels and their inner neighbours out: radius 2 */
    const int cx[2] = {x, x + w - 1}, cy[2] = {y, y + h - 1};
    for (int a = 0; a < 2; a++) {
        for (int b = 0; b < 2; b++) {
            int dx = a ? -1 : 1, dy = b ? -1 : 1;
            gfx_px(fb, cx[a], cy[b], false);
            gfx_px(fb, cx[a] + dx, cy[b], false);
            gfx_px(fb, cx[a], cy[b] + dy, false);
        }
    }
}

void gfx_wave(uint8_t *fb, int x0, int x1, int y, float amp, float wavelength, float phase) {
    int px = 0, py = 0;
    for (int x = x0; x <= x1; x++) {
        int yy = y + (int)lroundf(amp * sinf((float)x / wavelength * 6.2831853f + phase));
        if (x > x0) {
            gfx_line(fb, px, py, x, yy);
        } else {
            gfx_px(fb, x, yy, true);
        }
        px = x;
        py = yy;
    }
}

void gfx_pill(uint8_t *fb, int x, int y, int w, int h, float fraction) {
    /* rounded outline */
    for (int i = 2; i < w - 2; i++) {
        gfx_px(fb, x + i, y, true);
        gfx_px(fb, x + i, y + h - 1, true);
    }
    for (int j = 2; j < h - 2; j++) {
        gfx_px(fb, x, y + j, true);
        gfx_px(fb, x + w - 1, y + j, true);
    }
    gfx_px(fb, x + 1, y + 1, true);
    gfx_px(fb, x + w - 2, y + 1, true);
    gfx_px(fb, x + 1, y + h - 2, true);
    gfx_px(fb, x + w - 2, y + h - 2, true);

    if (fraction < 0) fraction = 0;
    if (fraction > 1) fraction = 1;
    int fill_w = (int)lroundf((float)(w - 4) * fraction);
    if (fill_w > 0) {
        gfx_fill_rect(fb, x + 2, y + 2, fill_w < 2 ? 2 : fill_w, h - 4, true);
    }
}

static const uint8_t *glyph_for(char c) {
    if (c == GFX_DEG[0]) return glyph_deg;
    if (c == GFX_MU[0]) return glyph_mu;
    if (c < FONT5X7_FIRST_CHAR || c > FONT5X7_LAST_CHAR) return NULL;
    return font5x7[c - FONT5X7_FIRST_CHAR];
}

int gfx_text_width(const char *s, int scale) {
    int n = (int)strlen(s);
    return n ? (n * 6 - 1) * scale : 0;
}

void gfx_text(uint8_t *fb, int x, int y, const char *s, int scale, gfx_text_style_t style) {
    if (style == GFX_TEXT_TAG) {
        gfx_rfill(fb, x - 1, y - 1, gfx_text_width(s, scale) + 2, 7 * scale + 2);
    }
    bool pixel_on = (style == GFX_TEXT_NORMAL);
    for (int i = 0; s[i]; i++) {
        const uint8_t *g = glyph_for(s[i]);
        if (!g) continue;
        int gx = x + i * 6 * scale;
        for (int col = 0; col < 5; col++) {
            for (int row = 0; row < 7; row++) {
                if ((g[col] >> row) & 1) {
                    gfx_fill_rect(fb, gx + col * scale, y + row * scale, scale, scale, pixel_on);
                }
            }
        }
    }
}

void gfx_text_center(uint8_t *fb, int y, const char *s, int scale) {
    gfx_text(fb, (OLED_WIDTH - gfx_text_width(s, scale)) / 2, y, s, scale, GFX_TEXT_NORMAL);
}

void gfx_text_right(uint8_t *fb, int x_right, int y, const char *s, int scale) {
    gfx_text(fb, x_right - gfx_text_width(s, scale), y, s, scale, GFX_TEXT_NORMAL);
}

void gfx_icon(uint8_t *fb, gfx_icon_t icon, int x, int y, int scale) {
    if (icon >= GFX_ICON_COUNT) return;
    for (int j = 0; j < 9 && icon_rows[icon][j]; j++) {
        const char *row = icon_rows[icon][j];
        for (int i = 0; row[i]; i++) {
            if (row[i] == '#') {
                gfx_fill_rect(fb, x + i * scale, y + j * scale, scale, scale, true);
            }
        }
    }
}

void gfx_hourglass(uint8_t *fb, int x, int y, float progress, int frame) {
    /* half-width of the glass for rows 1..11; row 0 and row 12 are the flat caps */
    static const int half_width[11] = {3, 3, 2, 1, 0, 0, 0, 1, 2, 3, 3};
    const int cx = x + 4;
    if (progress < 0) progress = 0;
    if (progress > 1) progress = 1;

    gfx_fill_rect(fb, x, y, 9, 1, true);
    gfx_fill_rect(fb, x, y + 12, 9, 1, true);
    for (int r = 1; r <= 11; r++) {
        int hw = half_width[r - 1];
        gfx_px(fb, cx - hw - 1, y + r, true);
        gfx_px(fb, cx + hw + 1, y + r, true);
    }

    /* upper chamber rows 1..4 drain from the top; lower chamber rows 8..11 fill from the bottom */
    int upper_rows = (int)ceilf((1.0f - progress) * 4.0f);
    int lower_rows = (int)floorf(progress * 4.0f);
    for (int k = 0; k < upper_rows; k++) {
        int r = 4 - k, hw = half_width[r - 1];
        gfx_fill_rect(fb, cx - hw, y + r, 2 * hw + 1, 1, true);
    }
    for (int k = 0; k < lower_rows; k++) {
        int r = 11 - k, hw = half_width[r - 1];
        gfx_fill_rect(fb, cx - hw, y + r, 2 * hw + 1, 1, true);
    }
    if (progress < 1.0f) {   /* falling grains through the neck */
        gfx_px(fb, cx, y + 5 + (frame % 3), true);
        gfx_px(fb, cx, y + 5 + ((frame + 1) % 3), true);
    }
}
