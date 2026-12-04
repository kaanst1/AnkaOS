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

static uint32_t next_cp(const char **sp) {
    const unsigned char *s = (const unsigned char *)*sp;
    uint32_t cp;
    int extra;
    if (s[0] < 0x80) { cp = s[0]; extra = 0; }
    else if ((s[0] & 0xE0) == 0xC0) { cp = s[0] & 0x1F; extra = 1; }
    else if ((s[0] & 0xF0) == 0xE0) { cp = s[0] & 0x0F; extra = 2; }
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
    while (*s) {
        const uint8_t *g = font_glyph(next_cp(&s));
        for (int row = 0; row < FONT_HEIGHT; row++)
            for (int col = 0; col < FONT_WIDTH; col++)
                if (g[row] & (0x80 >> col)) cv_fill(c, x + col * scale, y + row * scale, scale, scale, color);
        x += FONT_WIDTH * scale;
    }
    return x - start;
}

int cv_text_width(const char *s, int scale) {
    int n = 0;
    while (*s) { next_cp(&s); n++; }
    return n * FONT_WIDTH * scale;
}
