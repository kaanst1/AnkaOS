// Framebuffer üzerinde temel çizim işlemleri + fare imleci katmanı.
//
// İmleç bir "sprite": altında kalan pikseller saklanır, imleç taşınınca geri konur.
// Herhangi bir çizim imleçle kesişirse önce imleç kaldırılır, çizimden sonra tekrar
// çizilir; böylece ne imleç bozulur ne de arkasında iz kalır.
// Not: Tüm çizimler ana akıştan yapılır (kesme işleyicileri çizim yapmaz), bu yüzden kilit gerekmez.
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

static inline void raw_pixel(int64_t x, int64_t y, uint32_t color) {
    if (x < 0 || y < 0 || (uint64_t)x >= fb->width || (uint64_t)y >= fb->height) return;
    row_ptr(y)[x] = color;
}

// ---- Fare imleci -------------------------------------------------------------

#define CUR_W 12
#define CUR_H 19

// '#' = siyah kenar, '.' = beyaz iç, ' ' = saydam
static const char *cursor_shape[CUR_H] = {
    "#           ",
    "##          ",
    "#.#         ",
    "#..#        ",
    "#...#       ",
    "#....#      ",
    "#.....#     ",
    "#......#    ",
    "#.......#   ",
    "#........#  ",
    "#.........# ",
    "#......#####",
    "#...#..#    ",
    "#..# #..#   ",
    "#.#  #..#   ",
    "##    #..#  ",
    "#     #..#  ",
    "       #..# ",
    "        ##  ",
};

static bool cursor_enabled, cursor_drawn;
static int64_t cursor_x, cursor_y;
static uint32_t cursor_saved[CUR_H][CUR_W];

static void cursor_remove(void) {
    if (!cursor_drawn) return;
    for (int j = 0; j < CUR_H; j++)
        for (int i = 0; i < CUR_W; i++)
            if (cursor_shape[j][i] != ' ')
                raw_pixel(cursor_x + i, cursor_y + j, cursor_saved[j][i]);
    cursor_drawn = false;
}

static void cursor_paint(void) {
    if (!cursor_enabled || cursor_drawn) return;
    for (int j = 0; j < CUR_H; j++) {
        int64_t y = cursor_y + j;
        if (y < 0 || (uint64_t)y >= fb->height) continue;
        for (int i = 0; i < CUR_W; i++) {
            int64_t x = cursor_x + i;
            char c = cursor_shape[j][i];
            if (c == ' ' || x < 0 || (uint64_t)x >= fb->width) continue;
            cursor_saved[j][i] = row_ptr(y)[x];
            row_ptr(y)[x] = c == '#' ? 0x000000 : 0xFFFFFF;
        }
    }
    cursor_drawn = true;
}

static bool hits_cursor(int64_t x, int64_t y, int64_t w, int64_t h) {
    return cursor_drawn && x < cursor_x + CUR_W && x + w > cursor_x &&
           y < cursor_y + CUR_H && y + h > cursor_y;
}

void gfx_cursor_move(int64_t x, int64_t y) {
    if (!fb) return;
    cursor_remove();
    cursor_x = x;
    cursor_y = y;
    cursor_enabled = true;
    cursor_paint();
}

void gfx_cursor_hide(void) {
    if (!fb) return;
    cursor_remove();
    cursor_enabled = false;
}

// ---- Çizim -------------------------------------------------------------------

void gfx_put_pixel(int64_t x, int64_t y, uint32_t color) {
    if (!fb) return;
    bool hit = hits_cursor(x, y, 1, 1);
    if (hit) cursor_remove();
    raw_pixel(x, y, color);
    if (hit) cursor_paint();
}

void gfx_fill_rect(int64_t x, int64_t y, int64_t w, int64_t h, uint32_t color) {
    if (!fb) return;
    // Ekran dışına taşan kısmı kırp
    int64_t x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int64_t x1 = x + w, y1 = y + h;
    if (x1 > (int64_t)fb->width) x1 = (int64_t)fb->width;
    if (y1 > (int64_t)fb->height) y1 = (int64_t)fb->height;
    if (x0 >= x1 || y0 >= y1) return;

    bool hit = hits_cursor(x0, y0, x1 - x0, y1 - y0);
    if (hit) cursor_remove();
    for (int64_t j = y0; j < y1; j++) {
        volatile uint32_t *row = row_ptr(j);
        for (int64_t i = x0; i < x1; i++) row[i] = color;
    }
    if (hit) cursor_paint();
}

uint32_t gfx_lerp(uint32_t a, uint32_t b, uint64_t t, uint64_t max) {
    if (max == 0) return a;
    uint32_t r = (uint32_t)((((a >> 16) & 0xFF) * (max - t) + ((b >> 16) & 0xFF) * t) / max);
    uint32_t g = (uint32_t)((((a >> 8) & 0xFF) * (max - t) + ((b >> 8) & 0xFF) * t) / max);
    uint32_t bl = (uint32_t)(((a & 0xFF) * (max - t) + (b & 0xFF) * t) / max);
    return (r << 16) | (g << 8) | bl;
}

void gfx_draw_glyph(int64_t x, int64_t y, uint32_t codepoint, uint32_t fg, uint32_t bg) {
    if (!fb) return;
    bool hit = hits_cursor(x, y, FONT_WIDTH, FONT_HEIGHT);
    if (hit) cursor_remove();
    const uint8_t *g = font_glyph(codepoint);
    for (int row = 0; row < FONT_HEIGHT; row++) {
        for (int col = 0; col < FONT_WIDTH; col++) {
            if (g[row] & (0x80 >> col))
                raw_pixel(x + col, y + row, fg);
            else if (bg != GFX_TRANSPARENT)
                raw_pixel(x + col, y + row, bg);
        }
    }
    if (hit) cursor_paint();
}

int64_t gfx_draw_text(int64_t x, int64_t y, const char *s, uint32_t fg, uint32_t bg) {
    int64_t start = x;
    while (*s) {
        gfx_draw_glyph(x, y, utf8_next(&s), fg, bg);
        x += FONT_WIDTH;
    }
    return x - start;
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
    else if ((s[0] & 0xF8) == 0xF0) { cp = s[0] & 0x07; extra = 3; }
    else { *sp += 1; return 0xFFFD; }

    for (int i = 1; i <= extra; i++) {
        if ((s[i] & 0xC0) != 0x80) { *sp += i; return 0xFFFD; } // yarım dizi (NUL dahil)
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    *sp += 1 + extra;
    return cp;
}
