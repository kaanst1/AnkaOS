#pragma once
#include <stdint.h>
#include <stdbool.h>

struct limine_framebuffer;

void gfx_init(struct limine_framebuffer *fb);
bool gfx_ready(void);
uint32_t gfx_width(void);
uint32_t gfx_height(void);

void gfx_put_pixel(int64_t x, int64_t y, uint32_t color);
void gfx_fill_rect(int64_t x, int64_t y, int64_t w, int64_t h, uint32_t color);
uint32_t gfx_lerp(uint32_t a, uint32_t b, uint64_t t, uint64_t max);

// Bir glifi çizer. bg == GFX_TRANSPARENT ise arka plan boyanmaz.
#define GFX_TRANSPARENT 0xFF000000u
void gfx_draw_glyph(int64_t x, int64_t y, uint32_t codepoint, uint32_t fg, uint32_t bg);
// UTF-8 metin çizer (satır kaydırma yok), çizilen genişliği döner.
int64_t gfx_draw_text(int64_t x, int64_t y, const char *utf8, uint32_t fg, uint32_t bg);

// Metnin piksel genişliği (UTF-8)
int64_t gfx_text_width(const char *utf8);

// Fare imleci (sprite): taşı / gizle
void gfx_cursor_move(int64_t x, int64_t y);
void gfx_cursor_hide(void);

// UTF-8 çözücü: *s'den bir karakter okur, işaretçiyi ilerletir. Geçersizse U+FFFD.
uint32_t utf8_next(const char **s);
