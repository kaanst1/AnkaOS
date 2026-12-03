// Masaüstü: arka plan, üst çubuk (saat), terminal penceresi ve fareyle sürükleme.
#include <stdint.h>
#include <stdbool.h>
#include "ui.h"
#include "gfx.h"
#include "font.h"
#include "console.h"
#include "mouse.h"
#include "rtc.h"
#include "timer.h"
#include "kprintf.h"

#define COLOR_SKY_TOP    0x1B1F3B
#define COLOR_SKY_BOTTOM 0xE85D04
#define COLOR_BAR        0x14151F
#define COLOR_DIM        0x8D8B85
#define COLOR_TITLE      0x2B2D42
#define COLOR_TITLE_DRAG 0x3A3D5C
#define COLOR_TERM_BG    0x1A1B26
#define COLOR_SHADOW     0x101018

#define TOPBAR_H 28
#define TITLE_H  28
#define SHADOW   6
#define PAD      10

struct window {
    int64_t x, y, w, h;
    const char *title;
};

static struct window term;
static bool dragging;
static int64_t drag_dx, drag_dy;
static uint8_t last_buttons;
static bool mouse_ok;
static uint64_t next_clock_check;
static uint8_t last_second = 0xFF;

// ---- Arka plan ---------------------------------------------------------------

static void draw_clock(void) {
    struct rtc_time t;
    rtc_read(&t);
    if (t.second == last_second) return;
    last_second = t.second;
    char buf[32];
    ksnprintf(buf, sizeof buf, "%02u.%02u.%04u  %02u:%02u:%02u",
              t.day, t.month, t.year, t.hour, t.minute, t.second);
    int64_t w = gfx_text_width(buf);
    gfx_draw_text(gfx_width() - w - 12, (TOPBAR_H - FONT_HEIGHT) / 2, buf, UI_COLOR_TEXT, COLOR_BAR);
}

static void draw_topbar(void) {
    gfx_fill_rect(0, 0, gfx_width(), TOPBAR_H, COLOR_BAR);
    int64_t ty = (TOPBAR_H - FONT_HEIGHT) / 2;
    int64_t tx = 12 + gfx_draw_text(12, ty, "AnkaOS", UI_COLOR_ANKA, GFX_TRANSPARENT);
    gfx_draw_text(tx + 8, ty, "v" ANKAOS_VERSION, COLOR_DIM, GFX_TRANSPARENT);
    last_second = 0xFF;
    draw_clock();
}

// Masaüstü arka planının bir dikdörtgenini yeniden boyar (gradyan + gerekirse üst çubuk).
static void paint_background(int64_t x, int64_t y, int64_t w, int64_t h) {
    if (w <= 0 || h <= 0) return;
    int64_t sh = gfx_height();
    for (int64_t j = y < TOPBAR_H ? TOPBAR_H : y; j < y + h && j < sh; j++)
        gfx_fill_rect(x, j, w, 1, gfx_lerp(COLOR_SKY_TOP, COLOR_SKY_BOTTOM, (uint64_t)j, (uint64_t)sh));
    if (y < TOPBAR_H) draw_topbar();
}

// ---- Pencere -----------------------------------------------------------------

static void draw_title_bar(const struct window *win, bool active) {
    gfx_fill_rect(win->x, win->y, win->w, TITLE_H, active ? COLOR_TITLE_DRAG : COLOR_TITLE);
    gfx_fill_rect(win->x + 10, win->y + 9, 10, 10, 0xEF476F); // kapat
    gfx_fill_rect(win->x + 26, win->y + 9, 10, 10, 0xFFD166); // küçült
    gfx_fill_rect(win->x + 42, win->y + 9, 10, 10, 0x06D6A0); // büyüt
    int64_t tw = gfx_text_width(win->title);
    gfx_draw_text(win->x + (win->w - tw) / 2, win->y + (TITLE_H - FONT_HEIGHT) / 2,
                  win->title, 0xC9C7BE, GFX_TRANSPARENT);
}

static void draw_window(const struct window *win) {
    gfx_fill_rect(win->x + SHADOW, win->y + SHADOW, win->w, win->h, COLOR_SHADOW);
    gfx_fill_rect(win->x, win->y, win->w, win->h, COLOR_TERM_BG);
    draw_title_bar(win, dragging);
    // Gölge dikdörtgeninin dışında kalan iki küçük köşe arka plandır
    paint_background(win->x + win->w, win->y, SHADOW, SHADOW);
    paint_background(win->x, win->y + win->h, SHADOW, SHADOW);
}

static int64_t max64(int64_t a, int64_t b) { return a > b ? a : b; }
static int64_t min64(int64_t a, int64_t b) { return a < b ? a : b; }

// Pencereyi taşır: sadece eski konumdan açığa çıkan şeritler yeniden boyanır.
static void move_window(struct window *win, int64_t nx, int64_t ny) {
    int64_t ox = win->x, oy = win->y;
    if (nx == ox && ny == oy) return;
    int64_t W = win->w + SHADOW, H = win->h + SHADOW;

    win->x = nx;
    win->y = ny;
    draw_window(win);
    console_move(nx + PAD, ny + TITLE_H + PAD);

    bool overlap = nx < ox + W && nx + W > ox && ny < oy + H && ny + H > oy;
    if (!overlap) {
        paint_background(ox, oy, W, H);
        return;
    }
    if (ny > oy) paint_background(ox, oy, W, ny - oy);              // üst şerit
    if (ny < oy) paint_background(ox, ny + H, W, oy - ny);          // alt şerit
    int64_t ys = max64(oy, ny), ye = min64(oy, ny) + H;
    if (nx > ox) paint_background(ox, ys, nx - ox, ye - ys);        // sol şerit
    if (nx < ox) paint_background(nx + W, ys, ox - nx, ye - ys);    // sağ şerit
}

// ---- Genel API ---------------------------------------------------------------

void ui_init(void) {
    paint_background(0, 0, gfx_width(), gfx_height());

    uint32_t sw = gfx_width(), sh = gfx_height();
    term.w = sw * 3 / 4;
    term.h = (sh - TOPBAR_H) * 3 / 4;
    term.x = (sw - term.w) / 2;
    term.y = TOPBAR_H + (sh - TOPBAR_H - term.h) / 2;
    term.title = "Terminal";
    draw_window(&term);

    console_init(term.x + PAD, term.y + TITLE_H + PAD, term.w - 2 * PAD, term.h - TITLE_H - 2 * PAD,
                 UI_COLOR_TEXT, COLOR_TERM_BG);
}

bool ui_mouse_init(void) {
    mouse_ok = mouse_init(gfx_width(), gfx_height());
    return mouse_ok;
}

static void handle_mouse(void) {
    struct mouse_state m;
    if (!mouse_poll(&m)) return;

    bool left = m.buttons & MOUSE_LEFT;
    bool was_left = last_buttons & MOUSE_LEFT;
    last_buttons = m.buttons;

    if (left && !was_left) {
        // Başlık çubuğuna basıldı mı? (sol baştaki renkli düğmeler hariç)
        bool on_title = m.x >= term.x + 56 && m.x < term.x + term.w &&
                        m.y >= term.y && m.y < term.y + TITLE_H;
        if (on_title) {
            dragging = true;
            drag_dx = m.x - term.x;
            drag_dy = m.y - term.y;
            draw_title_bar(&term, true);
        }
    } else if (!left && was_left && dragging) {
        dragging = false;
        draw_title_bar(&term, false);
    }

    if (dragging) {
        int64_t sw = gfx_width(), sh = gfx_height();
        int64_t nx = m.x - drag_dx, ny = m.y - drag_dy;
        // Pencere tamamen kaybolmasın: en az 80 piksel ekranda kalsın, üst çubuğun altında dursun
        nx = max64(-(term.w - 80), min64(nx, sw - 80));
        ny = max64(TOPBAR_H, min64(ny, sh - TITLE_H));
        move_window(&term, nx, ny);
    }

    gfx_cursor_move(m.x, m.y);
}

void ui_poll(void) {
    if (mouse_ok) handle_mouse();
    if (timer_ticks() >= next_clock_check) {
        next_clock_check = timer_ticks() + TIMER_HZ / 4;
        draw_clock();
    }
}

// Kernel panic'te üst çubuğu kırmızıya boyar (ayrıntılar terminalde ve seri portta).
void panic_screen(void) {
    if (!gfx_ready()) return;
    gfx_fill_rect(0, 0, gfx_width(), TOPBAR_H, 0xC1121F);
    gfx_draw_text(12, (TOPBAR_H - FONT_HEIGHT) / 2,
                  "KERNEL PANIC: sistem durduruldu, ayrıntılar terminalde",
                  0xFFFFFF, GFX_TRANSPARENT);
}
