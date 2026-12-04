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
#include "settings.h"
#include "timer.h"
#include "kprintf.h"
#include "mm.h"
#include "sched.h"
#include "irq.h"
#include "smp.h"
#include "uwin.h"
#include "process.h"
#include "vfs.h"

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

// Kullanıcı programlarını başlatan düğmeler (üst çubukta, ayraçtan sonra)
struct launcher { const char *label, *path, *arg; };
static const struct launcher launchers[] = {
    { "Dosyalar", "/bin/dosyalar", "/ev" },
    { "Düzenle",  "/bin/duzenle",  NULL },
    { "Hesap",    "/bin/hesap",    NULL },
    { "Çizim",    "/bin/cizim",    NULL },
    { "Piyano",   "/bin/piyano",   NULL },
    { "Uçuş",     "/bin/ucus",     NULL },
    { "Ayarlar",  "/bin/ayarlar",  NULL },
};
#define LAUNCH_COUNT (int)(sizeof launchers / sizeof launchers[0])
static int64_t launch_x0[LAUNCH_COUNT], launch_x1[LAUNCH_COUNT];
static volatile int pending_launch = -1;   // tıklanan düğme: GUI kilidi dışında başlatılır

static struct window *app_window(enum app a) {
    return a == APP_TERMINAL ? term_win : a == APP_SISTEM ? sys_win : about_win;
}

static void draw_clock(bool force) {
    struct rtc_time t;
    rtc_read(&t);
    if (t.second == last_second && !force) return;
    last_second = t.second;
    char buf[32];
    if (settings_show_seconds())
        ksnprintf(buf, sizeof buf, "%02u.%02u.%04u  %02u:%02u:%02u", t.day, t.month, t.year, t.hour, t.minute, t.second);
    else
        ksnprintf(buf, sizeof buf, "%02u.%02u.%04u  %02u:%02u", t.day, t.month, t.year, t.hour, t.minute);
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
    // Ayraç + program düğmeleri
    surf_fill(bg, x + 6, 7, 1, WM_TOPBAR_H - 14, COLOR_DIM);
    x += 14;
    for (int i = 0; i < LAUNCH_COUNT; i++) {
        int64_t tw = gfx_text_width(launchers[i].label);
        launch_x0[i] = x;
        launch_x1[i] = x + tw + 20;
        surf_text(bg, x + 10, ty, launchers[i].label, UI_COLOR_ANKA, GFX_TRANSPARENT);
        x = launch_x1[i] + 2;
    }
    wm_invalidate((struct rect){ 0, 0, bg->w, WM_TOPBAR_H });
    draw_clock(true);
}

// Duvar kağıdı temaları (ayar: duvar=...): üstten alta degrade + köşe yazısının rengi
static const struct { const char *name; uint32_t top, bottom, mark; } walls[] = {
    { "anka",  COLOR_SKY_TOP, COLOR_SKY_BOTTOM, 0xF8A65A },
    { "gece",  0x070814,      0x2B2D6E,         0x6C6FB8 },
    { "deniz", 0x03256C,      0x2BB3C0,         0x9BE3EA },
    { "orman", 0x0F2417,      0x5A8F3C,         0xA8CF8E },
    { "gri",   0x2B2D42,      0x6C6F85,         0xA0A2B4 },
};
static int wall = 0;
static volatile int wall_pending = -1;      // ayar değişti: UI görevi kilit altında yeniden çizer
static volatile bool topbar_pending;

static void paint_wallpaper(void) {
    for (int64_t y = WM_TOPBAR_H; y < bg->h; y++)
        surf_fill(bg, 0, y, bg->w, 1, gfx_lerp(walls[wall].top, walls[wall].bottom, (uint64_t)y, (uint64_t)bg->h));
    // Köşede soluk büyük bir "AnkaOS" yazısı
    const char *mark = "AnkaOS";
    int scale = 4;
    int64_t w = gfx_text_width(mark) * scale;
    surf_text_scaled(bg, bg->w - w - 40, bg->h - 16 * scale - 30, mark, walls[wall].mark, scale);
}

void ui_set_wallpaper(const char *name) {
    for (int i = 0; i < (int)(sizeof walls / sizeof walls[0]); i++) {
        const char *a = walls[i].name, *b = name;
        while (*a && *a == *b) { a++; b++; }
        if (*a == *b) { wall_pending = i; return; }
    }
}

void ui_refresh_clock(void) { topbar_pending = true; }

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

    struct task_info tasks[16];
    int nt = sched_list(tasks, 16);
    ksnprintf(buf, sizeof buf, "%d (%lu geçiş)", nt, sched_switch_count());
    sysmon_row(s, 148, "Görev", buf, UI_COLOR_TEXT);

    struct irq_info ii;
    irq_info(&ii);
    if (ii.apic) ksnprintf(buf, sizeof buf, "APIC, %d çekirdek", smp_cpu_count());
    else ksnprintf(buf, sizeof buf, "PIC (eski)");
    sysmon_row(s, 172, "Kesmeler", buf, ii.apic ? COLOR_GREEN : COLOR_DIM);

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
            sys_win = wm_create("Sistem", sw - 340 - 30, WM_TOPBAR_H + 30, 340, 200, 0);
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
    for (int i = 0; i < LAUNCH_COUNT; i++)
        if (x >= launch_x0[i] && x < launch_x1[i]) { pending_launch = i; return; }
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
        gui_lock();
        struct window *w = open_app((enum app)a);
        if (w) wm_show(w);
        wm_flush();
        gui_unlock();
        return w != NULL;
    }
    return false;
}

void ui_list_windows(void) {
    gui_lock();
    for (int a = 0; a < APP_COUNT; a++) {
        struct window *w = app_window((enum app)a);
        if (!w) continue;
        kprintf("  %-10s %4ldx%-4ld @ %4ld,%-4ld  %s%s\n", w->title, w->w, w->h, w->x, w->y,
                !w->visible ? "küçültülmüş" : wm_is_focused(w) ? "önde" : "açık",
                w->maximized ? ", tam ekran" : "");
    }
    gui_unlock();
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
bool ui_terminal_focused(void) { return term_win && term_win->visible && !uwin_focused_takes_keys(); }

void ui_mouse_present(void) { mouse_ok = true; }   // USB fare bulununca

bool ui_mouse_init(void) {
    mouse_ok = mouse_init(gfx_width(), gfx_height());
    return mouse_ok;
}

void ui_poll(void) {
    gui_lock();
    struct mouse_state m;
    if (mouse_poll(&m)) wm_mouse(m.x, m.y, m.buttons);
    uwin_route_keys();          // öndeki pencere bir programınsa tuşlar ona

    if (bg && wall_pending >= 0) {
        wall = wall_pending;
        wall_pending = -1;
        paint_wallpaper();
        wm_invalidate((struct rect){ 0, WM_TOPBAR_H, bg->w, bg->h - WM_TOPBAR_H });
    }
    if (bg && topbar_pending) { topbar_pending = false; draw_topbar(); }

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
    gui_unlock();
}

// UI görevi: fare, saat ve canlı pencereler shell ne yaparsa yapsın akmaya devam eder
// Üst çubuktan tıklanan programı başlatır (ebeveyni yok: durum kaydı program bitince kendini siler)
static void launch(int i) {
    struct proc_status *st = kzalloc(sizeof *st);
    if (!st) return;
    st->heap_allocated = true;
    char *argv[2] = { (char *)launchers[i].path + 5, (char *)launchers[i].arg };
    const char *err = NULL;
    struct task *t = process_spawn(launchers[i].path, launchers[i].arg ? 2 : 1, argv, vfs_root(), st, &err, NULL, -1, -1);
    if (!t) { kfree(st); klog_warn("%s başlatılamadı: %s", launchers[i].label, err ? err : "?"); return; }
    st->orphaned = true;
}

void ui_task(void *arg) {
    (void)arg;
    for (;;) {
        int l = pending_launch;
        if (l >= 0) { pending_launch = -1; launch(l); }
        ui_poll();
        task_sleep_ms(5);
    }
}

// ---- Demo: her biri kendi görevinde çalışan sayaç pencereleri -----------------

struct demo {
    struct window *win;
    bool busy;              // true: hiç uyumayan, CPU'yu sonuna kadar kullanan görev
    volatile bool stop;
    uint64_t count;
};

static int demo_serial;

static void demo_close(struct window *w) {
    ((struct demo *)w->data)->stop = true;   // pencereyi görevin kendisi kapatır
}

static void demo_paint(struct demo *d, uint64_t frame) {
    struct surface *s = d->win->client;
    struct task *t = task_current();
    char buf[64];
    surf_fill(s, 0, 0, s->w, s->h, COLOR_TERM_BG);
    ksnprintf(buf, sizeof buf, "Sayaç  %lu", d->count);
    surf_text(s, 14, 12, buf, UI_COLOR_TEXT, GFX_TRANSPARENT);
    ksnprintf(buf, sizeof buf, "Görev  #%lu, %s", t->id, d->busy ? "yoğun (hiç uyumaz)" : "sakin (30 ms uyur)");
    surf_text(s, 14, 34, buf, COLOR_DIM, GFX_TRANSPARENT);
    ksnprintf(buf, sizeof buf, "CPU    %lu ms", t->cpu_ticks * 1000 / TIMER_HZ);
    surf_text(s, 14, 56, buf, COLOR_DIM, GFX_TRANSPARENT);
    // Kayan çubuk: görev çalıştıkça ilerler
    int64_t track = s->w - 28, pos = (int64_t)((frame * 6) % (uint64_t)(track - 40));
    surf_fill(s, 14, 82, track, 6, 0x2B2D42);
    surf_fill(s, 14 + pos, 82, 40, 6, d->busy ? 0xEF476F : COLOR_BLUE);
    wm_invalidate_client(d->win, 0, 0, s->w, s->h);
    wm_flush();
}

static void demo_task(void *arg) {
    struct demo *d = arg;
    uint64_t frame = 0, next_draw = 0;
    while (!d->stop && !task_current()->kill_requested) {
        if (d->busy) {
            d->count++;                       // hiç uyumaz: sadece kesintili zamanlayıcı durdurabilir
        } else {
            d->count++;
            task_sleep_ms(30);
        }
        if (timer_ticks() >= next_draw) {     // ekranı en fazla 20 kez/sn güncelle
            next_draw = timer_ticks() + TIMER_HZ / 20;
            gui_lock();
            demo_paint(d, frame++);
            gui_unlock();
        }
    }
    gui_lock();
    wm_destroy(d->win);
    wm_flush();
    gui_unlock();
    kfree(d);
}

uint64_t ui_spawn_demo(bool busy) {
    struct demo *d = kzalloc(sizeof *d);
    if (!d) return 0;
    d->busy = busy;
    int n = demo_serial++;
    char title[32];
    ksnprintf(title, sizeof title, "Demo %d", n + 1);
    gui_lock();
    d->win = wm_create(title, 70 + (n % 8) * 36, 70 + (n % 8) * 36, 300, 100, 0);
    if (d->win) {
        d->win->data = d;
        d->win->on_close = demo_close;
        wm_flush();
    }
    gui_unlock();
    if (!d->win) { kfree(d); return 0; }
    struct task *t = task_create(busy ? "demo-yogun" : "demo-sakin", demo_task, d, true);
    if (!t) {
        gui_lock();
        wm_destroy(d->win);
        gui_unlock();
        kfree(d);
        return 0;
    }
    return t->id;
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
