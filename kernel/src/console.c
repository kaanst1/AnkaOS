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
static bool cursor_visible, cursor_drawn;
static bool word_wrap;

static void draw_cell(int cx, int cy) {
    struct cell *c = &cells[cy][cx];
    gfx_draw_glyph(origin_x + cx * FONT_WIDTH, origin_y + cy * FONT_HEIGHT,
                   c->cp, c->fg, bg_color);
}

static void redraw_all(void) {
    cursor_drawn = false;
    gfx_fill_rect(origin_x, origin_y, cols * FONT_WIDTH, rows * FONT_HEIGHT, bg_color);
    for (int y = 0; y < rows; y++)
        for (int x = 0; x < cols; x++)
            if (cells[y][x].cp != ' ') draw_cell(x, y);
}

// İmleç: bulunduğu hücrenin altına 2 piksellik çizgi.
static void cursor_erase(void) {
    if (!cursor_drawn) return;
    cursor_drawn = false;
    if (cur_x < cols) draw_cell(cur_x, cur_y);
}

static void cursor_paint(void) {
    if (!cursor_visible || cur_x >= cols) return;
    gfx_fill_rect(origin_x + cur_x * FONT_WIDTH, origin_y + cur_y * FONT_HEIGHT + FONT_HEIGHT - 3,
                  FONT_WIDTH, 2, fg_color);
    cursor_drawn = true;
}

void console_set_cursor(bool visible) {
    if (!ready) return;
    cursor_erase();
    cursor_visible = visible;
    cursor_paint();
}

void console_clear(void) {
    for (int y = 0; y < rows; y++)
        for (int x = 0; x < cols; x++)
            cells[y][x] = (struct cell){ ' ', fg_color };
    cur_x = cur_y = 0;
    if (ready) {
        redraw_all();
        cursor_paint();
    }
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

static void putc_raw(uint32_t cp) {
    switch (cp) {
    case '\n': newline(); return;
    case '\r': cur_x = 0; return;
    case '\t':
        do { putc_raw(' '); } while (cur_x % 4 != 0);
        return;
    case '\b':
        // Satır başındaysak bir önceki satırın sonuna dön (alt satıra taşmış komut girdisi için)
        if (cur_x == 0) {
            if (cur_y == 0) return;
            cur_y--;
            cur_x = cols;
        }
        cur_x--;
        cells[cur_y][cur_x] = (struct cell){ ' ', fg_color };
        draw_cell(cur_x, cur_y);
        return;
    }
    if (cur_x >= cols) {
        if (word_wrap && cp == ' ') { newline(); return; } // satır başında boşluk basma
        if (word_wrap) {
            // Satırdaki son kelimenin başını bul; kelime satırdan kısaysa onu alt satıra taşı
            int start = cols;
            while (start > 0 && cells[cur_y][start - 1].cp != ' ') start--;
            if (start > 0) {
                struct cell word[MAX_COLS];
                int n = cols - start;
                for (int i = 0; i < n; i++) {
                    word[i] = cells[cur_y][start + i];
                    cells[cur_y][start + i] = (struct cell){ ' ', fg_color };
                    draw_cell(start + i, cur_y);
                }
                newline();
                for (int i = 0; i < n; i++) {
                    cells[cur_y][i] = word[i];
                    draw_cell(i, cur_y);
                }
                cur_x = n;
            } else {
                newline();
            }
        } else {
            newline();
        }
    }
    cells[cur_y][cur_x] = (struct cell){ cp, fg_color };
    draw_cell(cur_x, cur_y);
    cur_x++;
}

void console_putc(uint32_t cp) {
    if (!ready) return;
    cursor_erase();
    putc_raw(cp);
    cursor_paint();
}

void console_write(const char *s) {
    if (!ready) return;
    cursor_erase();
    while (*s) putc_raw(utf8_next(&s));
    cursor_paint();
}

void console_set_word_wrap(bool enabled) { word_wrap = enabled; }

// Konsolu yeni konuma taşı ve içeriği tampondan yeniden çiz (pencere sürükleme için).
void console_move(int64_t x, int64_t y) {
    origin_x = x;
    origin_y = y;
    if (!ready) return;
    redraw_all();
    cursor_paint();
}
