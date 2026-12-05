#include "lcd_screen.h"

#include <string.h>

#include "lcd_font.h"

// ---------- colors (stored high byte first) ----------

static uint16_t rgb(uint8_t r, uint8_t g, uint8_t b)
{
    uint16_t c = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
    return (uint16_t)((c << 8) | (c >> 8));
}

static uint16_t blend(uint8_t br, uint8_t bg, uint8_t bb, uint8_t fr, uint8_t fg, uint8_t fb, int a15)
{
    return rgb((uint8_t)((br * (15 - a15) + fr * a15) / 15), (uint8_t)((bg * (15 - a15) + fg * a15) / 15),
               (uint8_t)((bb * (15 - a15) + fb * a15) / 15));
}

typedef struct {
    uint8_t r, g, b;
} color_t;

static const color_t WHITE = {255, 255, 255};
static const color_t BAR = {0, 0, 0};

static color_t banner_color(const char *banner)
{
    if (!strcmp(banner, "granted")) return (color_t){27, 127, 58};
    if (!strcmp(banner, "denied")) return (color_t){180, 32, 32};
    if (!strcmp(banner, "lockout")) return (color_t){200, 100, 0};
    if (!strcmp(banner, "enrolling")) return (color_t){31, 79, 168};
    if (!strcmp(banner, "error")) return (color_t){120, 16, 16};
    return (color_t){50, 50, 50};  // locked
}

// ---------- primitives ----------

static void fill_rect(uint16_t *fb, int x0, int y0, int w, int h, uint16_t c)
{
    for (int y = y0 < 0 ? 0 : y0; y < y0 + h && y < LCD_H; y++) {
        for (int x = x0 < 0 ? 0 : x0; x < x0 + w && x < LCD_W; x++) fb[y * LCD_W + x] = c;
    }
}

static void draw_box(uint16_t *fb, int x0, int y0, int x1, int y1, int t, uint16_t c)
{
    fill_rect(fb, x0, y0, x1 - x0 + 1, t, c);
    fill_rect(fb, x0, y1 - t + 1, x1 - x0 + 1, t, c);
    fill_rect(fb, x0, y0, t, y1 - y0 + 1, c);
    fill_rect(fb, x1 - t + 1, y0, t, y1 - y0 + 1, c);
}

static const lcd_glyph_t *glyph(const lcd_font_t *f, char ch)
{
    unsigned char c = (unsigned char)ch;
    if (c < f->first || c > f->last) c = '?';
    return &f->glyphs[c - f->first];
}

static int text_width(const lcd_font_t *f, const char *s, int n)
{
    int w = 0;
    for (int i = 0; i < n && s[i]; i++) w += glyph(f, s[i])->width;
    return w;
}

// Draws n chars of s with its top-left at (x, y) on a solid bg color
static void draw_text(uint16_t *fb, const lcd_font_t *f, const char *s, int n, int x, int y, color_t bg, color_t fg)
{
    uint16_t pal[16];
    for (int a = 0; a < 16; a++) pal[a] = blend(bg.r, bg.g, bg.b, fg.r, fg.g, fg.b, a);

    for (int i = 0; i < n && s[i]; i++) {
        const lcd_glyph_t *g = glyph(f, s[i]);
        int row_bytes = (g->width + 1) / 2;
        const uint8_t *bits = f->bits + g->offset;
        for (int gy = 0; gy < f->height; gy++) {
            int py = y + gy;
            if (py < 0 || py >= LCD_H) continue;
            for (int gx = 0; gx < g->width; gx++) {
                int px = x + gx;
                if (px < 0 || px >= LCD_W) continue;
                uint8_t b = bits[gy * row_bytes + gx / 2];
                int a = (gx & 1) ? (b & 0x0F) : (b >> 4);
                if (a) fb[py * LCD_W + px] = pal[a];
            }
        }
        x += g->width;
    }
}

// Splits s into up to max_lines lines that fit in width (word wrap). The last
// line is cut with "..." if the text is still too long.
static int wrap(const lcd_font_t *f, const char *s, int width, int max_lines, char lines[][128])
{
    int n_lines = 0;
    while (*s && n_lines < max_lines) {
        while (*s == ' ') s++;
        int len = (int)strlen(s), fit = 0, last_space = -1;
        while (fit < len && text_width(f, s, fit + 1) <= width) {
            if (s[fit] == ' ') last_space = fit;
            fit++;
        }
        int take = fit;
        if (fit < len && last_space > 0 && n_lines < max_lines - 1) take = last_space;
        if (take > 126) take = 126;
        memcpy(lines[n_lines], s, take);
        lines[n_lines][take] = '\0';
        s += take;
        n_lines++;
        if (*s && n_lines == max_lines) {  // out of lines: end with "..."
            char *l = lines[n_lines - 1];
            int k = (int)strlen(l);
            while (k > 0 && text_width(f, l, k) + text_width(f, "...", 3) > width) k--;
            strcpy(l + k, "...");
        }
    }
    return n_lines;
}

// ---------- the screen ----------

void lcd_screen_compose(uint16_t *fb, const uint16_t *camera, bool mirror, const doorlock_status_t *st)
{
    // Camera image as the background
    if (camera) {
        for (int y = 0; y < LCD_H; y++) {
            const uint16_t *src = camera + y * LCD_W;
            uint16_t *dst = fb + y * LCD_W;
            if (mirror) {
                for (int x = 0; x < LCD_W; x++) dst[x] = src[LCD_W - 1 - x];
            } else {
                memcpy(dst, src, LCD_W * 2);
            }
        }
    } else {
        fill_rect(fb, 0, 0, LCD_W, LCD_H, rgb(20, 20, 20));
    }

    // Face boxes: green = good enough to check, yellow = not
    for (int i = 0; i < st->n_faces && i < FACE_AI_MAX_FACES; i++) {
        const face_ai_face_t *f = &st->faces[i];
        int x0 = f->x0, x1 = f->x1;
        if (mirror) {
            x0 = LCD_W - 1 - f->x1;
            x1 = LCD_W - 1 - f->x0;
        }
        bool ok = i == 0 && st->face_ok;
        draw_box(fb, x0, f->y0, x1, f->y1, 2, ok ? rgb(0, 230, 0) : rgb(255, 200, 0));
    }

    // Banner across the top
    const char *banner = st->banner ? st->banner : "locked";
    char title[48];
    if (!strcmp(banner, "granted")) {
        if (st->name[0]) {
            strcpy(title, "WELCOME ");
            strncat(title, st->name, sizeof(title) - strlen(title) - 1);
        } else {
            strcpy(title, "UNLOCKED");
        }
    } else if (!strcmp(banner, "denied")) {
        strcpy(title, "ACCESS DENIED");
    } else if (!strcmp(banner, "lockout")) {
        strcpy(title, "LOCKED OUT");
    } else if (!strcmp(banner, "enrolling")) {
        strcpy(title, "ENROLLING");
    } else if (!strcmp(banner, "error")) {
        strcpy(title, "ERROR");
    } else {
        strcpy(title, "LOCKED");
    }
    color_t bc = banner_color(banner);
    const int banner_h = lcd_font_big.height + 8;
    fill_rect(fb, 0, 0, LCD_W, banner_h, rgb(bc.r, bc.g, bc.b));
    char t[1][128];
    if (wrap(&lcd_font_big, title, LCD_W - 12, 1, t)) {
        int n = (int)strlen(t[0]);
        draw_text(fb, &lcd_font_big, t[0], n, (LCD_W - text_width(&lcd_font_big, t[0], n)) / 2, 4, bc, WHITE);
    }

    // Message bar along the bottom (1 or 2 lines)
    char lines[2][128];
    int n_lines = wrap(&lcd_font_small, st->message, LCD_W - 12, 2, lines);
    if (n_lines > 0) {
        const int line_h = lcd_font_small.height;
        int bar_h = n_lines * line_h + 8;
        int y = LCD_H - bar_h;
        fill_rect(fb, 0, y, LCD_W, bar_h, rgb(BAR.r, BAR.g, BAR.b));
        for (int i = 0; i < n_lines; i++) {
            int n = (int)strlen(lines[i]);
            draw_text(fb, &lcd_font_small, lines[i], n, (LCD_W - text_width(&lcd_font_small, lines[i], n)) / 2,
                      y + 4 + i * line_h, BAR, WHITE);
        }
    }

    // Small lock-state dot in the banner corner: green = open, red = closed
    fill_rect(fb, LCD_W - 14, 6, 8, 8, st->lock_open ? rgb(0, 255, 0) : rgb(255, 60, 60));
}
