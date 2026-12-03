#pragma once
#include <stdint.h>
#include <stdbool.h>

// Ekranın bir dikdörtgeninde çalışan metin konsolu (terminal penceresinin içi).
void console_init(int64_t x, int64_t y, int64_t w, int64_t h, uint32_t fg, uint32_t bg);
void console_putc(uint32_t codepoint);
void console_write(const char *utf8);
void console_set_color(uint32_t fg);
uint32_t console_get_color(void);
void console_clear(void);
void console_set_cursor(bool visible);
void console_set_word_wrap(bool enabled); // kelimeleri satır sonunda bölme
void console_move(int64_t x, int64_t y);
