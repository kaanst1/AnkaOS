// Kullanıcı programlarının pencereleri: program kendi bellekte çizer, uwin_draw ile pencereye kopyalar;
// tuş, fare ve kapatma olaylarını bir kuyruktan okur. Öndeki pencere bir programınsa klavye ona gider.
#include <stddef.h>
#include "uwin.h"
#include "wm.h"
#include "mm.h"
#include "irq.h"
#include "keyboard.h"
#include "timer.h"

#define QUEUE 128

struct uwin {
    struct window *win;
    struct task *owner;
    struct uwin_event q[QUEUE];
    volatile uint32_t head, tail;
    struct task *waiter;            // olay bekleyen program: olay gelince hemen uyandırılır
};

static void push(struct uwin *u, struct uwin_event e) {
    uint64_t f = irq_save();
    uint32_t next = (u->head + 1) % QUEUE;
    if (next != u->tail) {                 // dolu ise en yeni olay düşer
        u->q[u->head] = e;
        u->head = next;
    }
    if (u->waiter) task_wake(u->waiter);
    irq_restore(f);
}

static void on_close(struct window *w) {
    push(w->data, (struct uwin_event){ UWIN_EV_CLOSE, 0, 0, 0 });
}

static void on_mouse(struct window *w, int64_t x, int64_t y, uint8_t buttons, int kind) {
    uint32_t t = kind == 0 ? UWIN_EV_DOWN : kind == 1 ? UWIN_EV_UP : UWIN_EV_MOVE;
    push(w->data, (struct uwin_event){ t, (int32_t)x, (int32_t)y, buttons });
}

static void on_wheel(struct window *w, int64_t x, int64_t y, int delta) {
    push(w->data, (struct uwin_event){ UWIN_EV_WHEEL, (int32_t)x, (int32_t)y, delta });
}

struct uwin *uwin_create(struct task *owner, int64_t w, int64_t h, const char *title) {
    if (w < 16 || h < 16 || w > 1200 || h > 740) return NULL;
    struct uwin *u = kzalloc(sizeof *u);
    if (!u) return NULL;
    gui_lock();
    int64_t sw = gfx_width(), sh = gfx_height();
    u->win = wm_create(title, (sw - w) / 2 + 40, (sh - h) / 2, w, h, 0);
    if (u->win) {
        u->win->data = u;
        u->win->on_close = on_close;
        u->win->on_mouse = on_mouse;
        u->win->on_wheel = on_wheel;
        surf_fill(u->win->client, 0, 0, w, h, 0x000000);
        wm_flush();
    }
    gui_unlock();
    if (!u->win) { kfree(u); return NULL; }
    u->owner = owner;
    return u;
}

void uwin_destroy(struct uwin *u) {
    gui_lock();
    wm_destroy(u->win);
    wm_flush();
    gui_unlock();
    kfree(u);
}

bool uwin_draw(struct uwin *u, const uint32_t *px, int64_t w, int64_t h) {
    gui_lock();
    struct surface *s = u->win->client;
    bool ok = w == s->w && h == s->h;
    if (ok) {
        for (int64_t y = 0; y < h; y++)
            for (int64_t x = 0; x < w; x++) s->px[y * s->stride + x] = px[y * w + x] & 0xFFFFFF;
        wm_invalidate_client(u->win, 0, 0, w, h);
        wm_flush();
    }
    gui_unlock();
    return ok;
}

int uwin_next_event(struct uwin *u, struct uwin_event *out, uint64_t timeout_ms) {
    uint64_t end = timer_ticks() + timeout_ms * TIMER_HZ / 1000;
    for (;;) {
        if (u->head != u->tail) {
            uint64_t f = irq_save();
            *out = u->q[u->tail];
            u->tail = (u->tail + 1) % QUEUE;
            irq_restore(f);
            return 1;
        }
        uint64_t now = timer_ticks();
        if (now >= end || task_current()->kill_requested) return 0;
        // Olay gelince push uyandırır; en fazla 50 ms (Ctrl+C / kill yoklaması)
        uint64_t left = (end - now) * 1000 / TIMER_HZ;
        u->waiter = task_current();
        if (u->head == u->tail) task_sleep_ms(left < 50 ? (left ? left : 1) : 50);
        u->waiter = NULL;
    }
}

bool uwin_focused_takes_keys(void) {
    struct window *w = wm_focused();
    return w && w->on_close == on_close;
}

void uwin_route_keys(void) {
    struct window *w = wm_focused();
    if (!w || w->on_close != on_close) return;
    while (keyboard_has_key()) push(w->data, (struct uwin_event){ UWIN_EV_KEY, (int32_t)keyboard_getkey(), 0, 0 });
}
