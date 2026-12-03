// Framebuffer üzerinde temel çizim işlemleri.
#include <stddef.h>
#include <limine.h>
#include "gfx.h"
#include "font.h"

static struct limine_framebuffer *fb;

void gfx_init(struct limine_framebuffer *framebuffer) { fb = framebuffer; }
bool gfx_ready(void) { return fb != NULL; }
uint32_t gfx_width(void) { return fb ? (uint32_t)fb->width : 0; }
uint32_t gfx_height(void) { return fb ? (uint32_t)fb->height : 0; }

static inline volatile uint32_t *row_ptr(int64_t y) {
    return (volatile uint32_t *)((uint8_t *)fb->address + (uint64_t)y * fb->pitch);
}

void gfx_put_pixel(int64_t x, int64_t y, uint32_t color) {
    if (!fb || x < 0 || y < 0 || (uint64_t)x >= fb->width || (uint64_t)y >= fb->height) return;
    row_ptr(y)[x] = color;
}

void gfx_fill_rect(int64_t x, int64_t y, int64_t w, int64_t h, uint32_t color) {
    if (!fb) return;
    // Ekran dışına taşan kısmı kırp
    int64_t x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int64_t x1 = x + w, y1 = y + h;
    if (x1 > (int64_t)fb->width) x1 = (int64_t)fb->width;
    if (y1 > (int64_t)fb->height) y1 = (int64_t)fb->height;
    for (int64_t j = y0; j < y1; j++) {
        volatile uint32_t *row = row_ptr(j);
        for (int64_t i = x0; i < x1; i++) row[i] = color;
    }
}

uint32_t gfx_lerp(uint32_t a, uint32_t b, uint64_t t, uint64_t max) {
    if (max == 0) return a;
    uint32_t r = (uint32_t)((((a >> 16) & 0xFF) * (max - t) + ((b >> 16) & 0xFF) * t) / max);
    uint32_t g = (uint32_t)((((a >> 8) & 0xFF) * (max - t) + ((b >> 8) & 0xFF) * t) / max);
    uint32_t bl = (uint32_t)(((a & 0xFF) * (max - t) + (b & 0xFF) * t) / max);
    return (r << 16) | (g << 8) | bl;
}

void gfx_draw_glyph(int64_t x, int64_t y, uint32_t codepoint, uint32_t fg, uint32_t bg) {
    const uint8_t *g = font_glyph(codepoint);
    for (int row = 0; row < FONT_HEIGHT; row++) {
        for (int col = 0; col < FONT_WIDTH; col++) {
            if (g[row] & (0x80 >> col))
                gfx_put_pixel(x + col, y + row, fg);
            else if (bg != GFX_TRANSPARENT)
                gfx_put_pixel(x + col, y + row, bg);
        }
    }
}

int64_t gfx_draw_text(int64_t x, int64_t y, const char *s, uint32_t fg, uint32_t bg) {
    int64_t start = x;
    while (*s) {
        gfx_draw_glyph(x, y, utf8_next(&s), fg, bg);
        x += FONT_WIDTH;
    }
    return x - start;
}

uint32_t utf8_next(const char **sp) {
    const uint8_t *s = (const uint8_t *)*sp;
    uint32_t cp;
    int extra;
    if (s[0] < 0x80)      { cp = s[0];        extra = 0; }
    else if ((s[0] & 0xE0) == 0xC0) { cp = s[0] & 0x1F; extra = 1; }
    else if ((s[0] & 0xF0) == 0xE0) { cp = s[0] & 0x0F; extra = 2; }
    else if ((s[0] & 0xF8) == 0xF0) { cp = s[0] & 0x07; extra = 3; }
    else { *sp += 1; return 0xFFFD; }

    for (int i = 1; i <= extra; i++) {
        if ((s[i] & 0xC0) != 0x80) { *sp += i; return 0xFFFD; } // yarım dizi (NUL dahil)
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    *sp += 1 + extra;
    return cp;
}
