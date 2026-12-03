// Masaüstü: duvar kağıdı, üst çubuk (uygulama düğmeleri + saat) ve uygulama pencereleri.
#include <stdint.h>
#include <stddef.h>
#include "ui.h"
#include "wm.h"
#include "gfx.h"
#include "font.h"
#include "console.h"
#include "mouse.h"
#include "rtc.h"
#include "timer.h"
#include "kprintf.h"
#include "mm.h"

#define COLOR_SKY_TOP    0x1B1F3B
#define COLOR_SKY_BOTTOM 0xE85D04
#define COLOR_BAR        0x14151F
#define COLOR_BAR_HOVER  0x262838
#define COLOR_DIM        0x8D8B85
#define COLOR_TERM_BG    0x1A1B26
#define COLOR_GREEN      0x06D6A0
#define COLOR_BLUE       0x4CC9F0

static struct surface *bg;          // duvar kağıdı + üst çubuk
static bool mouse_ok;
static uint64_t next_clock_check, next_sysmon_update;
static uint8_t last_second = 0xFF;
static int64_t clock_x;             // saatin başladığı x (üst çubukta düğmeler bununla çakışmasın)

static struct window *term_win, *sys_win, *about_win;

// ---- üst çubuk ---------------------------------------------------------------

enum app { APP_TERMINAL, APP_SISTEM, APP_HAKKINDA, APP_COUNT };
static const char *app_labels[APP_COUNT] = { "Terminal", "Sistem", "Hakkında" };
static int64_t app_x0[APP_COUNT], app_x1[APP_COUNT];

static struct window *app_window(enum app a) {
    return a == APP_TERMINAL ? term_win : a == APP_SISTEM ? sys_win : about_win;
}

static void draw_clock(bool force) {
    struct rtc_time t;
    rtc_read(&t);
    if (t.second == last_second && !force) return;
    last_second = t.second;
    char buf[32];
    ksnprintf(buf, sizeof buf, "%02u.%02u.%04u  %02u:%02u:%02u",
              t.day, t.month, t.year, t.hour, t.minute, t.second);
    int64_t w = gfx_text_width(buf);
    clock_x = bg->w - w - 12;
    surf_text(bg, clock_x, (WM_TOPBAR_H - FONT_HEIGHT) / 2, buf, UI_COLOR_TEXT, COLOR_BAR);
    wm_invalidate((struct rect){ clock_x, 0, w, WM_TOPBAR_H });
}

static void draw_topbar(void) {
    surf_fill(bg, 0, 0, bg->w, WM_TOPBAR_H, COLOR_BAR);
    int64_t ty = (WM_TOPBAR_H - FONT_HEIGHT) / 2;
    int64_t x = 12 + surf_text(bg, 12, ty, "AnkaOS", UI_COLOR_ANKA, GFX_TRANSPARENT);
    x += 8 + surf_text(bg, x + 8, ty, "v" ANKAOS_VERSION, COLOR_DIM, GFX_TRANSPARENT);
    x += 28;

    // Uygulama düğmeleri: açık+önde = vurgulu, açık = normal, kapalı/küçük = soluk
    for (int a = 0; a < APP_COUNT; a++) {
        struct window *w = app_window((enum app)a);
        bool open = w && w->visible, focused = open && wm_is_focused(w);
        int64_t tw = gfx_text_width(app_labels[a]);
        app_x0[a] = x;
        app_x1[a] = x + tw + 20;
        if (focused) surf_fill(bg, x, 3, tw + 20, WM_TOPBAR_H - 6, COLOR_BAR_HOVER);
        surf_text(bg, x + 10, ty, app_labels[a], open ? UI_COLOR_TEXT : COLOR_DIM, GFX_TRANSPARENT);
        if (open) surf_fill(bg, x + 10, WM_TOPBAR_H - 5, tw, 2, focused ? UI_COLOR_ANKA : COLOR_DIM);
        x = app_x1[a] + 4;
    }
    wm_invalidate((struct rect){ 0, 0, bg->w, WM_TOPBAR_H });
    draw_clock(true);
}

static void paint_wallpaper(void) {
    for (int64_t y = WM_TOPBAR_H; y < bg->h; y++)
        surf_fill(bg, 0, y, bg->w, 1, gfx_lerp(COLOR_SKY_TOP, COLOR_SKY_BOTTOM, (uint64_t)y, (uint64_t)bg->h));
    // Köşede soluk büyük bir "AnkaOS" yazısı
    const char *mark = "AnkaOS";
    int scale = 4;
    int64_t w = gfx_text_width(mark) * scale;
    surf_text_scaled(bg, bg->w - w - 40, bg->h - 16 * scale - 30, mark, 0xF8A65A, scale);
}

// ---- Terminal ----------------------------------------------------------------

static void term_dirty(int64_t x, int64_t y, int64_t w, int64_t h) {
    wm_invalidate_client(term_win, x, y, w, h);
    wm_flush();
}

static void term_close(struct window *w) { wm_hide(w); }   // shell kapanmaz, sadece gizlenir
static void term_resize(struct window *w) { console_resize(w->client); }

// ---- Sistem monitörü ---------------------------------------------------------

static void sysmon_row(struct surface *s, int64_t y, const char *label, const char *value, uint32_t color) {
    surf_text(s, 16, y, label, COLOR_DIM, COLOR_TERM_BG);
    surf_text(s, 130, y, value, color, COLOR_TERM_BG);
}

static void sysmon_paint(void) {
    if (!sys_win || !sys_win->visible) return;
    struct surface *s = sys_win->client;
    surf_fill(s, 0, 0, s->w, s->h, COLOR_TERM_BG);
    char buf[64];

    uint64_t sec = timer_ticks() / TIMER_HZ;
    ksnprintf(buf, sizeof buf, "%02lu:%02lu:%02lu", sec / 3600, (sec / 60) % 60, sec % 60);
    sysmon_row(s, 14, "Açık kalma", buf, UI_COLOR_TEXT);

    struct pmm_stats p;
    pmm_get_stats(&p);
    uint64_t used = p.used_pages * PAGE_SIZE, total = p.usable_pages * PAGE_SIZE;
    ksnprintf(buf, sizeof buf, "%lu / %lu MiB", used >> 20, total >> 20);
    sysmon_row(s, 38, "Bellek", buf, UI_COLOR_TEXT);
    // kullanım çubuğu
    int64_t bw = s->w - 146, fill = total ? (int64_t)(used * (uint64_t)bw / total) : 0;
    if (fill < 2) fill = 2;
    surf_fill(s, 130, 58, bw, 6, 0x2B2D42);
    surf_fill(s, 130, 58, fill, 6, UI_COLOR_ANKA);

    struct heap_stats h;
    heap_get_stats(&h);
    ksnprintf(buf, sizeof buf, "%lu KiB (%lu blok)", h.mapped_bytes >> 10, h.blocks);
    sysmon_row(s, 76, "Heap", buf, UI_COLOR_TEXT);

    ksnprintf(buf, sizeof buf, "%d", wm_count());
    sysmon_row(s, 100, "Pencere", buf, UI_COLOR_TEXT);

    int64_t mx, my;
    wm_mouse_pos(&mx, &my);
    if (mouse_ok) ksnprintf(buf, sizeof buf, "%ld, %ld", mx, my);
    else ksnprintf(buf, sizeof buf, "yok");
    sysmon_row(s, 124, "Fare", buf, mouse_ok ? COLOR_GREEN : COLOR_DIM);

    wm_invalidate_client(sys_win, 0, 0, s->w, s->h);
}

static void sysmon_close(struct window *w) {
    wm_destroy(w);   // pencere ve surface'ı heap'e geri verilir
    sys_win = NULL;
    draw_topbar();
}

// ---- Hakkında ----------------------------------------------------------------

static void about_paint(void) {
    struct surface *s = about_win->client;
    surf_fill(s, 0, 0, s->w, s->h, COLOR_TERM_BG);
    surf_text_scaled(s, 24, 18, "AnkaOS", UI_COLOR_ANKA, 3);
    surf_text(s, 24 + 6 * 8 * 3 + 12, 18 + 26, "v" ANKAOS_VERSION, COLOR_DIM, GFX_TRANSPARENT);
    const char *lines[] = {
        "Sıfırdan yazılmış x86_64 hobi işletim sistemi.",
        "",
        "Kernel     C + biraz assembly, Limine önyükleyici",
        "Grafik     kendi compositor'ü ve pencere yöneticisi",
        "Yapay zeka Mark (ANKA), terminalde: mark",
        "",
        "github.com/kaanst1/AnkaOS",
    };
    for (int i = 0; i < 7; i++)
        surf_text(s, 24, 82 + i * 18, lines[i], i == 6 ? COLOR_BLUE : UI_COLOR_TEXT, GFX_TRANSPARENT);
    wm_invalidate_client(about_win, 0, 0, s->w, s->h);
}

static void about_close(struct window *w) {
    wm_destroy(w);
    about_win = NULL;
    draw_topbar();
}

// ---- uygulama açma / görev çubuğu --------------------------------------------

static struct window *open_app(enum app a) {
    int64_t sw = gfx_width(), sh = gfx_height();
    switch (a) {
    case APP_TERMINAL:
        return term_win;
    case APP_SISTEM:
        if (!sys_win) {
            sys_win = wm_create("Sistem", sw - 340 - 30, WM_TOPBAR_H + 30, 340, 150, 0);
            if (!sys_win) return NULL;
            sys_win->on_close = sysmon_close;
            sysmon_paint();
        }
        return sys_win;
    case APP_HAKKINDA:
        if (!about_win) {
            about_win = wm_create("Hakkında", (sw - 430) / 2, (sh - 230) / 2, 430, 220, WIN_NO_MINIMIZE);
            if (!about_win) return NULL;
            about_win->on_close = about_close;
            about_paint();
        }
        return about_win;
    default:
        return NULL;
    }
}

static void topbar_click(int64_t x) {
    for (int a = 0; a < APP_COUNT; a++) {
        if (x < app_x0[a] || x >= app_x1[a]) continue;
        struct window *w = app_window((enum app)a);
        if (w && w->visible && wm_is_focused(w) && !(w->flags & WIN_NO_MINIMIZE)) wm_hide(w);
        else if (w) wm_show(w);
        else open_app((enum app)a);
        wm_flush();
        return;
    }
}

bool ui_open(const char *name) {
    static const char *names[APP_COUNT] = { "terminal", "sistem", "hakkinda" };
    for (int a = 0; a < APP_COUNT; a++) {
        const char *p = name, *q = names[a];
        while (*p && *p == *q) { p++; q++; }
        if (*p || *q) continue;
        struct window *w = open_app((enum app)a);
        if (w) wm_show(w);
        wm_flush();
        return w != NULL;
    }
    return false;
}

void ui_list_windows(void) {
    for (int a = 0; a < APP_COUNT; a++) {
        struct window *w = app_window((enum app)a);
        if (!w) continue;
        kprintf("  %-10s %4ldx%-4ld @ %4ld,%-4ld  %s%s\n", w->title, w->w, w->h, w->x, w->y,
                !w->visible ? "küçültülmüş" : wm_is_focused(w) ? "önde" : "açık",
                w->maximized ? ", tam ekran" : "");
    }
}

// ---- genel -------------------------------------------------------------------

bool ui_init(void) {
    bg = surface_create(gfx_width(), gfx_height());
    if (!bg || !wm_init(bg)) return false;
    paint_wallpaper();
    wm_set_topbar_handler(topbar_click);
    wm_set_change_handler(draw_topbar);

    int64_t sw = gfx_width(), sh = gfx_height();
    int64_t w = sw * 3 / 4, h = (sh - WM_TOPBAR_H) * 3 / 4;
    term_win = wm_create("Terminal", (sw - w) / 2, WM_TOPBAR_H + (sh - WM_TOPBAR_H - h) / 2,
                         w - 2, h - WM_TITLE_H - 1, WIN_RESIZABLE);
    if (!term_win) return false;
    term_win->on_close = term_close;
    term_win->on_resize = term_resize;
    console_init(term_win->client, UI_COLOR_TEXT, COLOR_TERM_BG, term_dirty);
    draw_topbar();
    wm_flush();
    return true;
}

// Klavye, girdi kabul eden en üstteki pencereye gider. Sistem/Hakkında girdi almadığı için
// şimdilik bu her zaman terminal (görünürse); küçültülmüşse tuşlar hiçbir yere gitmez.
bool ui_terminal_focused(void) { return term_win && term_win->visible; }

bool ui_mouse_init(void) {
    mouse_ok = mouse_init(gfx_width(), gfx_height());
    return mouse_ok;
}

void ui_poll(void) {
    struct mouse_state m;
    if (mouse_ok && mouse_poll(&m)) wm_mouse(m.x, m.y, m.buttons);

    uint64_t now = timer_ticks();
    if (now >= next_clock_check) {
        next_clock_check = now + TIMER_HZ / 4;
        draw_clock(false);
    }
    if (sys_win && now >= next_sysmon_update) {
        next_sysmon_update = now + TIMER_HZ / 2;
        sysmon_paint();
    }
    wm_flush();
}

// Kernel panic'te üst çubuğu kırmızıya boyar (ayrıntılar terminalde ve seri portta).
void panic_screen(void) {
    if (!bg) return;
    if (term_win) wm_show(term_win); // ayrıntılar görünsün diye terminali öne getir (üst çubuğu da yeniden çizer)
    surf_fill(bg, 0, 0, bg->w, WM_TOPBAR_H, 0xC1121F);
    surf_text(bg, 12, (WM_TOPBAR_H - FONT_HEIGHT) / 2,
              "KERNEL PANIC: sistem durduruldu, ayrıntılar terminalde", 0xFFFFFF, GFX_TRANSPARENT);
    wm_invalidate((struct rect){ 0, 0, bg->w, WM_TOPBAR_H });
    wm_set_change_handler(NULL); // bundan sonra üst çubuk yeniden çizilmesin
    wm_flush();
}
