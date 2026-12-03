#pragma once
#include <stdint.h>
#include <stdbool.h>

struct limine_framebuffer;

// Piksel tamponu (0xRRGGBB). Ekranın kendisi de, pencerelerin içi de birer surface.
// Tüm çizimler clip dikdörtgenine (varsayılan: tüm surface) kırpılır.
struct surface {
    uint32_t *px;
    int64_t w, h;
    int64_t stride;                     // satır başına piksel
    int64_t cx0, cy0, cx1, cy1;         // clip dikdörtgeni [cx0, cx1) x [cy0, cy1)
};

struct rect { int64_t x, y, w, h; };

void gfx_init(struct limine_framebuffer *fb);
bool gfx_ready(void);
struct surface *gfx_screen(void);       // framebuffer'ın kendisi
uint32_t gfx_width(void);
uint32_t gfx_height(void);

struct surface *surface_create(int64_t w, int64_t h);   // heap'ten
void surface_destroy(struct surface *s);
void surf_set_clip(struct surface *s, struct rect r);
void surf_reset_clip(struct surface *s);

void surf_fill(struct surface *s, int64_t x, int64_t y, int64_t w, int64_t h, uint32_t color);
void surf_shade(struct surface *s, int64_t x, int64_t y, int64_t w, int64_t h, uint32_t alpha); // karart (0-255)
void surf_disc(struct surface *s, int64_t cx, int64_t cy, int64_t r, uint32_t color);
void surf_blit(struct surface *dst, int64_t dx, int64_t dy,
               const struct surface *src, int64_t sx, int64_t sy, int64_t w, int64_t h);

#define GFX_TRANSPARENT 0xFF000000u
// Glif çizer (scale = büyütme katsayısı). bg == GFX_TRANSPARENT ise arka plan boyanmaz.
void surf_glyph(struct surface *s, int64_t x, int64_t y, uint32_t cp, uint32_t fg, uint32_t bg, int scale);
// UTF-8 metin çizer, çizilen genişliği döner.
int64_t surf_text(struct surface *s, int64_t x, int64_t y, const char *utf8, uint32_t fg, uint32_t bg);
int64_t surf_text_scaled(struct surface *s, int64_t x, int64_t y, const char *utf8, uint32_t fg, int scale);

uint32_t gfx_lerp(uint32_t a, uint32_t b, uint64_t t, uint64_t max);
int64_t gfx_text_width(const char *utf8);

// UTF-8 çözücü: *s'den bir karakter okur, işaretçiyi ilerletir. Geçersizse U+FFFD.
uint32_t utf8_next(const char **s);

static inline bool rect_empty(struct rect r) { return r.w <= 0 || r.h <= 0; }
struct rect rect_intersect(struct rect a, struct rect b);
struct rect rect_union(struct rect a, struct rect b);
