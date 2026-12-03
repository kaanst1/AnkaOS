#include "font.h"

const uint8_t *font_glyph(uint32_t cp) {
    if (cp >= 32 && cp < 127) return font_glyphs[cp - 32];
    for (int i = 95; i < FONT_GLYPH_COUNT; i++)
        if (font_codepoints[i] == cp) return font_glyphs[i];
    return font_glyphs['?' - 32];
}
