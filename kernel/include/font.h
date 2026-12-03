#pragma once
#include <stdint.h>

#define FONT_WIDTH  8
#define FONT_HEIGHT 16
#define FONT_GLYPH_COUNT (95 + 12) // ASCII 32-126 + Türkçe karakterler

extern const uint32_t font_codepoints[FONT_GLYPH_COUNT];
extern const uint8_t font_glyphs[FONT_GLYPH_COUNT][FONT_HEIGHT];

// Unicode kod noktası için glif döner; yoksa '?' glifi.
const uint8_t *font_glyph(uint32_t codepoint);
