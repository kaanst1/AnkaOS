// Metin konsolu: karakterleri bir hücre tamponunda tutar, terminal penceresinin
// surface'ına çizer ve değişen bölgeyi pencere yöneticisine bildirir.
#include <stddef.h>
#include "console.h"
#include "gfx.h"
#include "font.h"
#include "sched.h"

#define MAX_COLS 240
#define MAX_ROWS 100
#define PAD_X 8
#define PAD_Y 6

struct cell {
    uint32_t cp;
    uint32_t fg;
};

static struct cell cells[MAX_ROWS][MAX_COLS];
static struct surface *surf;
static console_dirty_fn dirty_fn;
static int cols, rows;
static int cur_x, cur_y;
static uint32_t fg_color, bg_color;
static bool ready;
static bool cursor_visible, cursor_drawn;
static bool word_wrap;
static struct rect dirty;           // bu işlemde değişen bölge (biriktirilir)

// Konsol hazır olmadan (pencere yokken) gelen çıktı burada birikir, init'te basılır.
// Renk değişimleri 0x01 + 4 baytlık renk olarak kodlanır.
static uint8_t early[16384];
static size_t early_len;

static void early_append(const void *data, size_t n) {
    if (early_len + n > sizeof early - 1) return; // sonda NUL için yer kalsın
    for (size_t i = 0; i < n; i++) early[early_len++] = ((const uint8_t *)data)[i];
}

static void mark(int64_t x, int64_t y, int64_t w, int64_t h) {
    dirty = rect_union(dirty, (struct rect){ x, y, w, h });
}

static void flush(void) {
    if (!rect_empty(dirty) && dirty_fn) dirty_fn(dirty.x, dirty.y, dirty.w, dirty.h);
    dirty = (struct rect){ 0, 0, 0, 0 };
}

static inline int64_t cell_x(int cx) { return PAD_X + cx * FONT_WIDTH; }
static inline int64_t cell_y(int cy) { return PAD_Y + cy * FONT_HEIGHT; }

static void draw_cell(int cx, int cy) {
    struct cell *c = &cells[cy][cx];
    surf_glyph(surf, cell_x(cx), cell_y(cy), c->cp, c->fg, bg_color, 1);
    mark(cell_x(cx), cell_y(cy), FONT_WIDTH, FONT_HEIGHT);
}

static void redraw_all(void) {
    cursor_drawn = false;
    surf_fill(surf, 0, 0, surf->w, surf->h, bg_color);
    for (int y = 0; y < rows; y++)
        for (int x = 0; x < cols; x++)
            if (cells[y][x].cp != ' ')
                surf_glyph(surf, cell_x(x), cell_y(y), cells[y][x].cp, cells[y][x].fg, bg_color, 1);
    mark(0, 0, surf->w, surf->h);
}

// ---- imleç: bulunduğu hücrenin altına 2 piksellik çizgi ----

static void cursor_erase(void) {
    if (!cursor_drawn) return;
    cursor_drawn = false;
    if (cur_x < cols) draw_cell(cur_x, cur_y);
}

static void cursor_paint(void) {
    if (!cursor_visible || cur_x >= cols) return;
    surf_fill(surf, cell_x(cur_x), cell_y(cur_y) + FONT_HEIGHT - 3, FONT_WIDTH, 2, fg_color);
    mark(cell_x(cur_x), cell_y(cur_y), FONT_WIDTH, FONT_HEIGHT);
    cursor_drawn = true;
}

static void console_set_cursor_unlocked(bool visible) {
    if (!ready) return;
    cursor_erase();
    cursor_visible = visible;
    cursor_paint();
    flush();
}

void console_set_cursor(bool visible) {
    gui_lock();
    console_set_cursor_unlocked(visible);
    gui_unlock();
}

// ---- yerleşim -----------------------------------------------------------------

static void layout(struct surface *s) {
    surf = s;
    cols = (int)((s->w - 2 * PAD_X) / FONT_WIDTH);
    rows = (int)((s->h - 2 * PAD_Y) / FONT_HEIGHT);
    if (cols > MAX_COLS) cols = MAX_COLS;
    if (rows > MAX_ROWS) rows = MAX_ROWS;
    if (cols < 1) cols = 1;
    if (rows < 1) rows = 1;
}

static void console_clear_unlocked(void) {
    for (int y = 0; y < MAX_ROWS; y++)
        for (int x = 0; x < MAX_COLS; x++)
            cells[y][x] = (struct cell){ ' ', fg_color };
    cur_x = cur_y = 0;
    if (!ready) return;
    redraw_all();
    cursor_paint();
    flush();
}

void console_clear(void) {
    gui_lock();
    console_clear_unlocked();
    gui_unlock();
}

static void putc_raw(uint32_t cp);

void console_init(struct surface *s, uint32_t fg, uint32_t bg, console_dirty_fn on_dirty) {
    layout(s);
    fg_color = fg;
    bg_color = bg;
    dirty_fn = on_dirty;
    ready = true;
    console_clear();

    // Erken çıktıyı (renkleriyle) bas
    early[early_len] = 0; // utf8_next yarım diziyi NUL'da durdursun
    for (size_t i = 0; i < early_len; ) {
        if (early[i] == 0x01 && i + 5 <= early_len) {
            fg_color = (uint32_t)early[i + 1] | (uint32_t)early[i + 2] << 8 |
                       (uint32_t)early[i + 3] << 16 | (uint32_t)early[i + 4] << 24;
            i += 5;
            continue;
        }
        const char *p = (const char *)&early[i];
        uint32_t cp = utf8_next(&p);
        i = (size_t)((const uint8_t *)p - early);
        putc_raw(cp);
    }
    early_len = 0;
    fg_color = fg;
    cursor_paint();
    flush();
}

bool console_ready(void) { return ready; }

static void console_resize_unlocked(struct surface *s) {
    layout(s);
    // İmleç artık ekran dışında kaldıysa içeriği yukarı kaydır, son satırlar görünsün
    if (cur_y >= rows) {
        int shift = cur_y - rows + 1;
        for (int y = 0; y < MAX_ROWS; y++)
            for (int x = 0; x < MAX_COLS; x++)
                cells[y][x] = y + shift < MAX_ROWS ? cells[y + shift][x] : (struct cell){ ' ', fg_color };
        cur_y -= shift;
    }
    if (cur_x > cols) cur_x = cols;
    redraw_all();
    cursor_paint();
    flush();
}

void console_resize(struct surface *s) {
    gui_lock();
    console_resize_unlocked(s);
    gui_unlock();
}

void console_set_color(uint32_t fg) {
    fg_color = fg;
    if (!ready) {
        uint8_t m[5] = { 0x01, (uint8_t)fg, (uint8_t)(fg >> 8), (uint8_t)(fg >> 16), (uint8_t)(fg >> 24) };
        early_append(m, 5);
    }
}
uint32_t console_get_color(void) { return fg_color; }
void console_set_word_wrap(bool enabled) { word_wrap = enabled; }

// Bir satır yukarı kaydır: hücreleri ve pikselleri bellekte kaydır (yeniden çizmekten hızlı)
static void scroll(void) {
    for (int y = 1; y < rows; y++)
        for (int x = 0; x < MAX_COLS; x++)
            cells[y - 1][x] = cells[y][x];
    for (int x = 0; x < MAX_COLS; x++)
        cells[rows - 1][x] = (struct cell){ ' ', fg_color };

    int64_t top = cell_y(0), line_px = FONT_HEIGHT, area_h = (int64_t)rows * FONT_HEIGHT;
    for (int64_t j = 0; j < area_h - line_px; j++) {
        uint32_t *d = surf->px + (top + j) * surf->stride;
        uint32_t *s = surf->px + (top + j + line_px) * surf->stride;
        for (int64_t i = 0; i < surf->w; i++) d[i] = s[i];
    }
    surf_fill(surf, 0, top + area_h - line_px, surf->w, line_px, bg_color);
    mark(0, top, surf->w, area_h);
}

static void newline(void) {
    cur_x = 0;
    if (++cur_y >= rows) {
        scroll();
        cur_y = rows - 1;
    }
}

// ANSI kaçışlarının küçük bir alt kümesi: ESC [ n D (imleç sola, silmeden), ESC [ n C (sağa).
// Diğer ESC [ ... dizileri (ör. renk 'm') yutulur. Satır düzenleyiciler (kabuk) imleci böyle taşır.
static int esc_state, esc_n;

static void cursor_left(void) {
    if (cur_x == 0) {
        if (cur_y == 0) return;
        cur_y--;
        cur_x = cols;
    }
    cur_x--;
}

static void putc_raw(uint32_t cp) {
    if (esc_state == 1) {
        if (cp == '[') { esc_state = 2; esc_n = 0; return; }
        esc_state = 0;
    } else if (esc_state == 2) {
        if (cp >= '0' && cp <= '9') { if (esc_n < 1000) esc_n = esc_n * 10 + (int)(cp - '0'); return; }
        if (cp == ';') return;
        esc_state = 0;
        int n = esc_n ? esc_n : 1;
        if (cp == 'D') while (n--) cursor_left();
        else if (cp == 'C') while (n--) { if (cur_x < cols - 1) cur_x++; else if (cur_y < rows - 1) { cur_x = 0; cur_y++; } }
        return;
    }
    if (cp == 27) { esc_state = 1; return; }
    switch (cp) {
    case '\n': newline(); return;
    case '\r': cur_x = 0; return;
    case '\t':
        do { putc_raw(' '); } while (cur_x % 4 != 0);
        return;
    case '\b':
        // Satır başındaysak bir önceki satırın sonuna dön (alt satıra taşmış komut girdisi için)
        if (cur_x == 0 && cur_y == 0) return;
        cursor_left();
        cells[cur_y][cur_x] = (struct cell){ ' ', fg_color };
        draw_cell(cur_x, cur_y);
        return;
    }
    if (cur_x >= cols) {
        if (word_wrap && cp == ' ') { newline(); return; } // satır başında boşluk basma
        int start = cols;
        if (word_wrap)  // satırdaki son kelimenin başını bul
            while (start > 0 && cells[cur_y][start - 1].cp != ' ') start--;
        if (word_wrap && start > 0) {
            // Kelime satırdan kısa: onu alt satıra taşı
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
    }
    cells[cur_y][cur_x] = (struct cell){ cp, fg_color };
    draw_cell(cur_x, cur_y);
    cur_x++;
}

static void console_putc_unlocked(uint32_t cp) {
    if (!ready) {
        if (cp < 0x80) { uint8_t c = (uint8_t)cp; early_append(&c, 1); }
        return;
    }
    cursor_erase();
    putc_raw(cp);
    cursor_paint();
    flush();
}

void console_putc(uint32_t cp) {
    gui_lock();
    console_putc_unlocked(cp);
    gui_unlock();
}

static void console_write_unlocked(const char *s) {
    if (!ready) {
        size_t n = 0;
        while (s[n]) n++;
        early_append(s, n);
        return;
    }
    cursor_erase();
    while (*s) putc_raw(utf8_next(&s));
    cursor_paint();
    flush();
}

void console_write(const char *s) {
    gui_lock();
    console_write_unlocked(s);
    gui_unlock();
}
