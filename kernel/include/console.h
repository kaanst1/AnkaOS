#pragma once
#include <stdint.h>
#include <stdbool.h>

struct surface;

// Konsol değişen bölgeyi (surface koordinatlarında) bu geri çağrıyla bildirir;
// pencere yöneticisi o bölgeyi ekrana yansıtır.
typedef void (*console_dirty_fn)(int64_t x, int64_t y, int64_t w, int64_t h);

// Bir surface (terminal penceresinin içi) üzerinde çalışan metin konsolu.
void console_init(struct surface *s, uint32_t fg, uint32_t bg, console_dirty_fn on_dirty);
void console_resize(struct surface *s);     // pencere boyutu değişti
void console_putc(uint32_t codepoint);
void console_write(const char *utf8);
void console_set_color(uint32_t fg);
uint32_t console_get_color(void);
void console_clear(void);
void console_set_cursor(bool visible);
void console_set_word_wrap(bool enabled);   // kelimeleri satır sonunda bölme
bool console_ready(void);
