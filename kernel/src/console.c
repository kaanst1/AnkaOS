// Metin konsolu: karakterleri bir hücre tamponunda tutar, ekrana çizer.
// Tampon sayesinde kaydırma (scroll) yaparken framebuffer'dan okumak gerekmiyor
// ve ileride pencere yeniden çizildiğinde içerik kaybolmayacak.
#include <stdbool.h>
#include <stddef.h>
#include "console.h"
#include "gfx.h"
#include "font.h"

#define MAX_COLS 240
#define MAX_ROWS 100

struct cell {
    uint32_t cp;
    uint32_t fg;
};

static struct cell cells[MAX_ROWS][MAX_COLS];
static int64_t origin_x, origin_y;
static int cols, rows;
static int cur_x, cur_y;
static uint32_t fg_color, bg_color;
static bool ready;

static void draw_cell(int cx, int cy) {
    struct cell *c = &cells[cy][cx];
    gfx_draw_glyph(origin_x + cx * FONT_WIDTH, origin_y + cy * FONT_HEIGHT,
                   c->cp, c->fg, bg_color);
}

static void redraw_all(void) {
    gfx_fill_rect(origin_x, origin_y, cols * FONT_WIDTH, rows * FONT_HEIGHT, bg_color);
    for (int y = 0; y < rows; y++)
        for (int x = 0; x < cols; x++)
            if (cells[y][x].cp != ' ') draw_cell(x, y);
}

void console_clear(void) {
    for (int y = 0; y < rows; y++)
        for (int x = 0; x < cols; x++)
            cells[y][x] = (struct cell){ ' ', fg_color };
    cur_x = cur_y = 0;
    if (ready) redraw_all();
}

void console_init(int64_t x, int64_t y, int64_t w, int64_t h, uint32_t fg, uint32_t bg) {
    origin_x = x;
    origin_y = y;
    cols = (int)(w / FONT_WIDTH);
    rows = (int)(h / FONT_HEIGHT);
    if (cols > MAX_COLS) cols = MAX_COLS;
    if (rows > MAX_ROWS) rows = MAX_ROWS;
    fg_color = fg;
    bg_color = bg;
    ready = true;
    console_clear();
}

void console_set_color(uint32_t fg) { fg_color = fg; }
uint32_t console_get_color(void) { return fg_color; }

static void scroll(void) {
    for (int y = 1; y < rows; y++)
        for (int x = 0; x < cols; x++)
            cells[y - 1][x] = cells[y][x];
    for (int x = 0; x < cols; x++)
        cells[rows - 1][x] = (struct cell){ ' ', fg_color };
    redraw_all();
}

static void newline(void) {
    cur_x = 0;
    if (++cur_y >= rows) {
        scroll();
        cur_y = rows - 1;
    }
}

void console_putc(uint32_t cp) {
    if (!ready) return;
    switch (cp) {
    case '\n': newline(); return;
    case '\r': cur_x = 0; return;
    case '\t':
        do { console_putc(' '); } while (cur_x % 4 != 0);
        return;
    case '\b':
        if (cur_x > 0) {
            cur_x--;
            cells[cur_y][cur_x] = (struct cell){ ' ', fg_color };
            draw_cell(cur_x, cur_y);
        }
        return;
    }
    if (cur_x >= cols) newline();
    cells[cur_y][cur_x] = (struct cell){ cp, fg_color };
    draw_cell(cur_x, cur_y);
    cur_x++;
}

void console_write(const char *s) {
    while (*s) console_putc(utf8_next(&s));
}
