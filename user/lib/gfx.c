// Kullanıcı programları için pencere sarmalayıcıları ve basit çizim (font kernel ile ortak).
#include "anka.h"
#include "font.h"

int win_create(int w, int h, const char *t) { return (int)syscall3(SYS_WIN_CREATE, w, h, (long)t); }
int win_draw(int win, const uint32_t *px, int w, int h) { return (int)syscall4(SYS_WIN_DRAW, win, (long)px, w, h); }
int win_event(int win, struct win_event *ev, uint32_t t) { return (int)syscall3(SYS_WIN_EVENT, win, (long)ev, t); }

bool cv_init(struct canvas *c, int w, int h) {
    c->px = malloc((size_t)w * (size_t)h * 4);
    c->w = w;
    c->h = h;
    return c->px != NULL;
}

void cv_fill(struct canvas *c, int x, int y, int w, int h, uint32_t color) {
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > c->w ? c->w : x + w, y1 = y + h > c->h ? c->h : y + h;
    for (int j = y0; j < y1; j++)
        for (int i = x0; i < x1; i++) c->px[j * c->w + i] = color;
}

void cv_disc(struct canvas *c, int cx, int cy, int r, uint32_t color) {
    for (int dy = -r; dy <= r; dy++)
        for (int dx = -r; dx <= r; dx++)
            if (dx * dx + dy * dy <= r * r + r) {
                int x = cx + dx, y = cy + dy;
                if (x >= 0 && y >= 0 && x < c->w && y < c->h) c->px[y * c->w + x] = color;
            }
}

uint32_t utf8_next(const char **sp) {
    const unsigned char *s = (const unsigned char *)*sp;
    uint32_t cp;
    int extra;
    if (s[0] < 0x80) { cp = s[0]; extra = 0; }
    else if ((s[0] & 0xE0) == 0xC0) { cp = s[0] & 0x1F; extra = 1; }
    else if ((s[0] & 0xF0) == 0xE0) { cp = s[0] & 0x0F; extra = 2; }
    else if ((s[0] & 0xF8) == 0xF0) { cp = s[0] & 0x07; extra = 3; }   // 4 bayt (emoji, eski yazılar)
    else { *sp += 1; return '?'; }
    for (int i = 1; i <= extra; i++) {
        if ((s[i] & 0xC0) != 0x80) { *sp += i; return '?'; }
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    *sp += 1 + extra;
    return cp;
}

int cv_text(struct canvas *c, int x, int y, const char *s, uint32_t color, int scale) {
    int start = x;
    if (scale == 1) {
        while (*s) { cv_glyph(c, x, y, utf8_next(&s), color); x += FONT_WIDTH; }
        return x - start;
    }
    while (*s) {
        const uint8_t *g = font_glyph(utf8_next(&s));
        for (int row = 0; row < FONT_HEIGHT; row++)
            for (int col = 0; col < FONT_WIDTH; col++)
                if (g[row] & (0x80 >> col)) cv_fill(c, x + col * scale, y + row * scale, scale, scale, color);
        x += FONT_WIDTH * scale;
    }
    return x - start;
}

int cv_text_width(const char *s, int scale) {
    int n = 0;
    while (*s) { utf8_next(&s); n++; }
    return n * FONT_WIDTH * scale;
}

void cv_glyph(struct canvas *c, int x, int y, uint32_t cp, uint32_t fg) {
    const uint8_t *g = font_glyph(cp);
    for (int row = 0; row < FONT_HEIGHT; row++) {
        int py = y + row;
        if (py < 0 || py >= c->h) continue;
        uint8_t bits = g[row];
        if (!bits) continue;
        uint32_t *line = c->px + py * c->w;
        for (int col = 0; col < FONT_WIDTH; col++)
            if (bits & (0x80 >> col)) {
                int px = x + col;
                if (px >= 0 && px < c->w) line[px] = fg;
            }
    }
}

int utf8_put(char *o, uint32_t cp) {
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | cp >> 6); o[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000) {
        o[0] = (char)(0xE0 | cp >> 12); o[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); o[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    if (cp > 0x10FFFF) cp = 0xFFFD;
    o[0] = (char)(0xF0 | cp >> 18); o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); o[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}
