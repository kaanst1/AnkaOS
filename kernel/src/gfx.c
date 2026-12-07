// Grafik temel katmanı: surface (piksel tamponu) ve kırpmalı çizim işlemleri.
#include <stddef.h>
#include <limine.h>
#include "gfx.h"
#include "font.h"
#include "mm.h"

static struct surface screen;
static bool ready;

void gfx_init(struct limine_framebuffer *fb) {
    screen.px = (uint32_t *)fb->address;
    screen.w = (int64_t)fb->width;
    screen.h = (int64_t)fb->height;
    screen.stride = (int64_t)(fb->pitch / 4);
    surf_reset_clip(&screen);
    ready = true;
}

bool gfx_ready(void) { return ready; }
struct surface *gfx_screen(void) { return &screen; }
uint32_t gfx_width(void) { return (uint32_t)screen.w; }
uint32_t gfx_height(void) { return (uint32_t)screen.h; }

// ---- dikdörtgen yardımcıları -------------------------------------------------

static int64_t max64(int64_t a, int64_t b) { return a > b ? a : b; }
static int64_t min64(int64_t a, int64_t b) { return a < b ? a : b; }

struct rect rect_intersect(struct rect a, struct rect b) {
    int64_t x0 = max64(a.x, b.x), y0 = max64(a.y, b.y);
    int64_t x1 = min64(a.x + a.w, b.x + b.w), y1 = min64(a.y + a.h, b.y + b.h);
    return (struct rect){ x0, y0, x1 - x0, y1 - y0 };
}

struct rect rect_union(struct rect a, struct rect b) {
    if (rect_empty(a)) return b;
    if (rect_empty(b)) return a;
    int64_t x0 = min64(a.x, b.x), y0 = min64(a.y, b.y);
    int64_t x1 = max64(a.x + a.w, b.x + b.w), y1 = max64(a.y + a.h, b.y + b.h);
    return (struct rect){ x0, y0, x1 - x0, y1 - y0 };
}

// ---- surface -----------------------------------------------------------------

struct surface *surface_create(int64_t w, int64_t h) {
    if (w <= 0 || h <= 0) return NULL;
    struct surface *s = kmalloc(sizeof *s);
    if (!s) return NULL;
    s->px = kmalloc((size_t)(w * h) * sizeof(uint32_t));
    if (!s->px) { kfree(s); return NULL; }
    s->w = w;
    s->h = h;
    s->stride = w;
    surf_reset_clip(s);
    return s;
}

void surface_destroy(struct surface *s) {
    if (!s) return;
    kfree(s->px);
    kfree(s);
}

void surf_set_clip(struct surface *s, struct rect r) {
    struct rect c = rect_intersect(r, (struct rect){ 0, 0, s->w, s->h });
    s->cx0 = c.x;
    s->cy0 = c.y;
    s->cx1 = c.x + max64(c.w, 0);
    s->cy1 = c.y + max64(c.h, 0);
}

void surf_reset_clip(struct surface *s) {
    s->cx0 = 0;
    s->cy0 = 0;
    s->cx1 = s->w;
    s->cy1 = s->h;
}

// İstenen dikdörtgeni clip'e kırpar; boşsa false
static bool clip(const struct surface *s, int64_t *x, int64_t *y, int64_t *w, int64_t *h) {
    int64_t x0 = max64(*x, s->cx0), y0 = max64(*y, s->cy0);
    int64_t x1 = min64(*x + *w, s->cx1), y1 = min64(*y + *h, s->cy1);
    if (x0 >= x1 || y0 >= y1) return false;
    *x = x0; *y = y0; *w = x1 - x0; *h = y1 - y0;
    return true;
}

static inline void plot(struct surface *s, int64_t x, int64_t y, uint32_t c) {
    if (x < s->cx0 || y < s->cy0 || x >= s->cx1 || y >= s->cy1) return;
    s->px[y * s->stride + x] = c;
}

// ---- çizim -------------------------------------------------------------------

void surf_fill(struct surface *s, int64_t x, int64_t y, int64_t w, int64_t h, uint32_t color) {
    if (!clip(s, &x, &y, &w, &h)) return;
    for (int64_t j = 0; j < h; j++) {
        uint32_t *row = s->px + (y + j) * s->stride + x;
        for (int64_t i = 0; i < w; i++) row[i] = color;
    }
}

void surf_shade(struct surface *s, int64_t x, int64_t y, int64_t w, int64_t h, uint32_t alpha) {
    if (!clip(s, &x, &y, &w, &h)) return;
    uint32_t keep = 255 - alpha;
    for (int64_t j = 0; j < h; j++) {
        uint32_t *row = s->px + (y + j) * s->stride + x;
        for (int64_t i = 0; i < w; i++) {
            uint32_t p = row[i];
            uint32_t r = ((p >> 16) & 0xFF) * keep / 255;
            uint32_t g = ((p >> 8) & 0xFF) * keep / 255;
            uint32_t b = (p & 0xFF) * keep / 255;
            row[i] = (r << 16) | (g << 8) | b;
        }
    }
}

void surf_disc(struct surface *s, int64_t cx, int64_t cy, int64_t r, uint32_t color) {
    for (int64_t dy = -r; dy <= r; dy++)
        for (int64_t dx = -r; dx <= r; dx++)
            if (dx * dx + dy * dy <= r * r + r) plot(s, cx + dx, cy + dy, color);
}

void surf_blit(struct surface *dst, int64_t dx, int64_t dy,
               const struct surface *src, int64_t sx, int64_t sy, int64_t w, int64_t h) {
    // Kaynağın sınırlarına kırp
    if (sx < 0) { dx -= sx; w += sx; sx = 0; }
    if (sy < 0) { dy -= sy; h += sy; sy = 0; }
    if (sx + w > src->w) w = src->w - sx;
    if (sy + h > src->h) h = src->h - sy;
    // Hedefin clip'ine kırp
    int64_t x = dx, y = dy, cw = w, ch = h;
    if (w <= 0 || h <= 0 || !clip(dst, &x, &y, &cw, &ch)) return;
    sx += x - dx;
    sy += y - dy;
    for (int64_t j = 0; j < ch; j++) {
        uint32_t *d = dst->px + (y + j) * dst->stride + x;
        const uint32_t *sr = src->px + (sy + j) * src->stride + sx;
        for (int64_t i = 0; i < cw; i++) d[i] = sr[i];
    }
}

void surf_glyph(struct surface *s, int64_t x, int64_t y, uint32_t cp, uint32_t fg, uint32_t bg, int scale) {
    const uint8_t *g = font_glyph(cp);
    for (int row = 0; row < FONT_HEIGHT; row++) {
        for (int col = 0; col < FONT_WIDTH; col++) {
            bool on = g[row] & (0x80 >> col);
            if (!on && bg == GFX_TRANSPARENT) continue;
            uint32_t c = on ? fg : bg;
            if (scale == 1) plot(s, x + col, y + row, c);
            else surf_fill(s, x + col * scale, y + row * scale, scale, scale, c);
        }
    }
}

int64_t surf_text(struct surface *s, int64_t x, int64_t y, const char *str, uint32_t fg, uint32_t bg) {
    int64_t start = x;
    while (*str) {
        surf_glyph(s, x, y, utf8_next(&str), fg, bg, 1);
        x += FONT_WIDTH;
    }
    return x - start;
}

int64_t surf_text_scaled(struct surface *s, int64_t x, int64_t y, const char *str, uint32_t fg, int scale) {
    int64_t start = x;
    while (*str) {
        surf_glyph(s, x, y, utf8_next(&str), fg, GFX_TRANSPARENT, scale);
        x += FONT_WIDTH * scale;
    }
    return x - start;
}

uint32_t gfx_lerp(uint32_t a, uint32_t b, uint64_t t, uint64_t max) {
    if (max == 0) return a;
    uint32_t r = (uint32_t)((((a >> 16) & 0xFF) * (max - t) + ((b >> 16) & 0xFF) * t) / max);
    uint32_t g = (uint32_t)((((a >> 8) & 0xFF) * (max - t) + ((b >> 8) & 0xFF) * t) / max);
    uint32_t bl = (uint32_t)(((a & 0xFF) * (max - t) + (b & 0xFF) * t) / max);
    return (r << 16) | (g << 8) | bl;
}

int64_t gfx_text_width(const char *s) {
    int64_t w = 0;
    while (*s) { utf8_next(&s); w += FONT_WIDTH; }
    return w;
}

uint32_t utf8_next(const char **sp) {
    const uint8_t *s = (const uint8_t *)*sp;
    uint32_t cp;
    int extra;
    if (s[0] < 0x80)      { cp = s[0];        extra = 0; }
    else if ((s[0] & 0xE0) == 0xC0) { cp = s[0] & 0x1F; extra = 1; }
    else if ((s[0] & 0xF0) == 0xE0) { cp = s[0] & 0x0F; extra = 2; }
    else if ((s[0] & 0xF8) == 0xF0) { cp = s[0] & 0x07; extra = 3; }   // 4 bayt (emoji, eski yazılar)
    else if ((s[0] & 0xF8) == 0xF0) { cp = s[0] & 0x07; extra = 3; }
    else { *sp += 1; return 0xFFFD; }

    for (int i = 1; i <= extra; i++) {
        if ((s[i] & 0xC0) != 0x80) { *sp += i; return 0xFFFD; } // yarım dizi (NUL dahil)
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    *sp += 1 + extra;
    return cp;
}
