// Pencere yöneticisi + compositor.
//
// Her pencere kendi surface'ına çizer. Ekranda bir şey değişince o bölge "kirli" işaretlenir.
// wm_flush() her kirli bölge için:
//   1) arka planı (duvar kağıdı + üst çubuk) arka tampona kopyalar,
//   2) pencereleri alttan üste doğru (gölge, çerçeve, başlık, içerik) üstüne çizer,
//   3) fare imlecini en üste çizer,
//   4) sonucu framebuffer'a kopyalar.
// Böylece pencereler serbestçe üst üste biner, imleç hiçbir şeyi bozmaz ve ekrana
// yarım çizilmiş kare yansımaz.
#include <stddef.h>
#include "wm.h"
#include "mm.h"
#include "mouse.h"

#define MAX_WINDOWS 16
#define MAX_DIRTY   8
#define SHADOW      8
#define BTN_R       6

#define C_BORDER        0x0E0F16
#define C_TITLE_ACTIVE  0x2B2D42
#define C_TITLE_INACT   0x3B3D4C
#define C_TITLE_TEXT    0xE9E7DF
#define C_TITLE_TEXT_IN 0x9A988F
#define C_BTN_CLOSE     0xEF476F
#define C_BTN_MIN       0xFFD166
#define C_BTN_MAX       0x06D6A0
#define C_BTN_OFF       0x55576A

static struct surface *screen, *back, *bg;
static struct window *z[MAX_WINDOWS];      // z[0] en altta, z[zcount-1] en üstte
static int zcount;
static struct rect dirty[MAX_DIRTY];
static int ndirty;
static bool composing;

static int64_t mouse_x, mouse_y;
static uint8_t mouse_buttons;
static struct window *dragging;
static struct window *pressed;      // içerik alanına basılan pencere (bırakılana kadar sürükleme olayları ona)
static int64_t drag_dx, drag_dy;
static void (*topbar_handler)(int64_t x);
static void (*change_handler)(void);

static void changed(void) { if (change_handler) change_handler(); }

// ---- kirli bölgeler ----------------------------------------------------------

void wm_invalidate(struct rect r) {
    r = rect_intersect(r, (struct rect){ 0, 0, screen->w, screen->h });
    if (rect_empty(r)) return;
    // Çakışan bir bölge varsa onunla birleştir
    for (int i = 0; i < ndirty; i++) {
        struct rect in = rect_intersect(dirty[i], r);
        if (!rect_empty(in)) { dirty[i] = rect_union(dirty[i], r); return; }
    }
    if (ndirty == MAX_DIRTY) {      // yer yok: hepsini tek bölgede topla
        for (int i = 1; i < ndirty; i++) dirty[0] = rect_union(dirty[0], dirty[i]);
        dirty[0] = rect_union(dirty[0], r);
        ndirty = 1;
        return;
    }
    dirty[ndirty++] = r;
}

static struct rect outer_rect(const struct window *w) {
    return (struct rect){ w->x, w->y, w->w + SHADOW, w->h + SHADOW };
}

static struct rect client_rect(const struct window *w) {
    return (struct rect){ w->x + 1, w->y + WM_TITLE_H, w->w - 2, w->h - WM_TITLE_H - 1 };
}

void wm_invalidate_client(struct window *w, int64_t x, int64_t y, int64_t cw, int64_t ch) {
    if (!w->visible) return;
    struct rect c = client_rect(w);
    wm_invalidate(rect_intersect((struct rect){ c.x + x, c.y + y, cw, ch }, c));
}

// ---- çizim -------------------------------------------------------------------

#define CUR_W 12
#define CUR_H 19
static const char *cursor_shape[CUR_H] = {
    "#           ", "##          ", "#.#         ", "#..#        ", "#...#       ",
    "#....#      ", "#.....#     ", "#......#    ", "#.......#   ", "#........#  ",
    "#.........# ", "#......#####", "#...#..#    ", "#..# #..#   ", "#.#  #..#   ",
    "##    #..#  ", "#     #..#  ", "       #..# ", "        ##  ",
};

static void draw_cursor(struct surface *s) {
    for (int j = 0; j < CUR_H; j++)
        for (int i = 0; i < CUR_W; i++) {
            char c = cursor_shape[j][i];
            if (c != ' ') surf_fill(s, mouse_x + i, mouse_y + j, 1, 1, c == '#' ? 0x000000 : 0xFFFFFF);
        }
}

static struct window *top_visible(void) {
    for (int i = zcount - 1; i >= 0; i--)
        if (z[i]->visible) return z[i];
    return NULL;
}

bool wm_is_focused(const struct window *w) { return w && w == top_visible(); }
struct window *wm_focused(void) { return top_visible(); }

static void draw_window(struct surface *s, struct window *w, bool active) {
    surf_shade(s, w->x + SHADOW, w->y + SHADOW, w->w, w->h, 70);             // yumuşak gölge
    surf_fill(s, w->x, w->y, w->w, w->h, C_BORDER);                           // 1 px kenarlık
    surf_fill(s, w->x + 1, w->y + 1, w->w - 2, WM_TITLE_H - 1, active ? C_TITLE_ACTIVE : C_TITLE_INACT);

    int64_t cy = w->y + WM_TITLE_H / 2;
    surf_disc(s, w->x + 16, cy, BTN_R, active ? C_BTN_CLOSE : C_BTN_OFF);
    surf_disc(s, w->x + 36, cy, BTN_R, active && !(w->flags & WIN_NO_MINIMIZE) ? C_BTN_MIN : C_BTN_OFF);
    surf_disc(s, w->x + 56, cy, BTN_R, active && (w->flags & WIN_RESIZABLE) ? C_BTN_MAX : C_BTN_OFF);

    int64_t tw = gfx_text_width(w->title);
    surf_text(s, w->x + (w->w - tw) / 2, w->y + (WM_TITLE_H - 16) / 2, w->title,
              active ? C_TITLE_TEXT : C_TITLE_TEXT_IN, GFX_TRANSPARENT);

    struct rect c = client_rect(w);
    surf_blit(s, c.x, c.y, w->client, 0, 0, c.w, c.h);
}

static struct surface *overlay;
static int64_t ov_x, ov_y;
static void (*ov_click)(void);

static struct rect overlay_rect(void) {
    return (struct rect){ ov_x, ov_y, overlay->w + SHADOW, overlay->h + SHADOW };
}

void wm_set_overlay(struct surface *s, int64_t x, int64_t y, void (*on_click)(void)) {
    if (overlay) wm_invalidate(overlay_rect());
    overlay = s;
    ov_x = x;
    ov_y = y;
    ov_click = on_click;
    if (overlay) wm_invalidate(overlay_rect());
}

static void compose(struct rect r) {
    surf_set_clip(back, r);
    surf_blit(back, r.x, r.y, bg, r.x, r.y, r.w, r.h);
    struct window *top = top_visible();
    for (int i = 0; i < zcount; i++) {
        struct window *w = z[i];
        if (!w->visible) continue;
        if (rect_empty(rect_intersect(outer_rect(w), r))) continue;
        draw_window(back, w, w == top);
    }
    if (overlay && !rect_empty(rect_intersect(overlay_rect(), r))) {
        surf_shade(back, ov_x + SHADOW, ov_y + SHADOW, overlay->w, overlay->h, 70);
        surf_blit(back, ov_x, ov_y, overlay, 0, 0, overlay->w, overlay->h);
    }
    draw_cursor(back);
    surf_reset_clip(back);

    // Arka tampondan framebuffer'a kopyala
    surf_set_clip(screen, r);
    surf_blit(screen, r.x, r.y, back, r.x, r.y, r.w, r.h);
    surf_reset_clip(screen);
}

void wm_flush(void) {
    if (!back || composing) return;     // panik sırasında iç içe çağrıya karşı
    composing = true;
    while (ndirty > 0) {
        struct rect r = dirty[--ndirty];
        compose(r);
    }
    composing = false;
}

// ---- pencere yönetimi --------------------------------------------------------

bool wm_init(struct surface *background) {
    screen = gfx_screen();
    bg = background;
    back = surface_create(screen->w, screen->h);
    if (!back) return false;
    mouse_x = screen->w / 2;
    mouse_y = screen->h / 2;
    wm_invalidate((struct rect){ 0, 0, screen->w, screen->h });
    return true;
}

static void z_remove(struct window *w) {
    for (int i = 0; i < zcount; i++) {
        if (z[i] != w) continue;
        for (int j = i; j < zcount - 1; j++) z[j] = z[j + 1];
        zcount--;
        return;
    }
}

struct window *wm_create(const char *title, int64_t x, int64_t y, int64_t cw, int64_t ch, uint32_t flags) {
    if (zcount == MAX_WINDOWS) return NULL;
    struct window *w = kzalloc(sizeof *w);
    if (!w) return NULL;
    w->client = surface_create(cw, ch);
    if (!w->client) { kfree(w); return NULL; }
    surf_fill(w->client, 0, 0, cw, ch, 0x1A1B26);

    int i = 0;
    for (; title[i] && i < (int)sizeof(w->title) - 1; i++) w->title[i] = title[i];
    w->title[i] = '\0';
    w->x = x;
    w->y = y;
    w->w = cw + 2;
    w->h = ch + WM_TITLE_H + 1;
    w->flags = flags;
    w->visible = true;
    // Önceki öndeki pencere artık pasif: başlığı yeniden (pasif renkte) çizilmeli
    struct window *old_top = top_visible();
    if (old_top) wm_invalidate(outer_rect(old_top));
    z[zcount++] = w;
    wm_invalidate(outer_rect(w));
    changed();
    return w;
}

void wm_destroy(struct window *w) {
    if (dragging == w) dragging = NULL;
    if (pressed == w) pressed = NULL;
    z_remove(w);
    wm_invalidate(outer_rect(w));
    surface_destroy(w->client);
    kfree(w);
    // Yeni odaklanan pencerenin başlığı aktif renge dönsün
    struct window *t = top_visible();
    if (t) wm_invalidate(outer_rect(t));
    changed();
}

void wm_focus(struct window *w) {
    struct window *old = top_visible();
    if (old == w && z[zcount - 1] == w) return;
    z_remove(w);
    z[zcount++] = w;
    wm_invalidate(outer_rect(w));
    if (old && old != w) wm_invalidate(outer_rect(old));
    changed();
}

void wm_show(struct window *w) {
    w->visible = true;
    wm_focus(w);
    wm_invalidate(outer_rect(w));
    changed();
}

void wm_hide(struct window *w) {
    if (!w->visible) return;
    w->visible = false;
    if (dragging == w) dragging = NULL;
    wm_invalidate(outer_rect(w));
    struct window *t = top_visible();
    if (t) wm_invalidate(outer_rect(t));
    changed();
}

int wm_count(void) { return zcount; }

static void set_geometry(struct window *w, int64_t x, int64_t y, int64_t ow, int64_t oh) {
    int64_t cw = ow - 2, ch = oh - WM_TITLE_H - 1;
    struct surface *ns = surface_create(cw, ch);
    if (!ns) return;                     // bellek yoksa boyutu değiştirme
    surf_fill(ns, 0, 0, cw, ch, 0x1A1B26);
    wm_invalidate(outer_rect(w));
    surface_destroy(w->client);
    w->client = ns;
    w->x = x;
    w->y = y;
    w->w = ow;
    w->h = oh;
    if (w->on_resize) w->on_resize(w);
    wm_invalidate(outer_rect(w));
}

void wm_toggle_maximize(struct window *w) {
    if (!(w->flags & WIN_RESIZABLE)) return;
    if (!w->maximized) {
        w->saved_x = w->x; w->saved_y = w->y; w->saved_w = w->w; w->saved_h = w->h;
        set_geometry(w, 0, WM_TOPBAR_H, screen->w, screen->h - WM_TOPBAR_H);
        w->maximized = true;
    } else {
        set_geometry(w, w->saved_x, w->saved_y, w->saved_w, w->saved_h);
        w->maximized = false;
    }
}

static void move_window(struct window *w, int64_t nx, int64_t ny) {
    // En az 80 piksel ekranda kalsın, üst çubuğun altına girmesin
    if (nx < -(w->w - 80)) nx = -(w->w - 80);
    if (nx > screen->w - 80) nx = screen->w - 80;
    if (ny < WM_TOPBAR_H) ny = WM_TOPBAR_H;
    if (ny > screen->h - WM_TITLE_H) ny = screen->h - WM_TITLE_H;
    if (nx == w->x && ny == w->y) return;
    wm_invalidate(outer_rect(w));
    w->x = nx;
    w->y = ny;
    wm_invalidate(outer_rect(w));
}

// ---- fare --------------------------------------------------------------------

void wm_set_topbar_handler(void (*fn)(int64_t x)) { topbar_handler = fn; }
void wm_mouse_pos(int64_t *x, int64_t *y) { *x = mouse_x; *y = mouse_y; }
void wm_set_change_handler(void (*fn)(void)) { change_handler = fn; }

static bool in_button(const struct window *w, int64_t bx, int64_t x, int64_t y) {
    int64_t cx = w->x + bx, cy = w->y + WM_TITLE_H / 2;
    return x >= cx - BTN_R - 2 && x <= cx + BTN_R + 2 && y >= cy - BTN_R - 2 && y <= cy + BTN_R + 2;
}

static void click(int64_t x, int64_t y) {
    if (y < WM_TOPBAR_H) {
        if (topbar_handler) topbar_handler(x);
        return;
    }
    for (int i = zcount - 1; i >= 0; i--) {
        struct window *w = z[i];
        if (!w->visible || x < w->x || x >= w->x + w->w || y < w->y || y >= w->y + w->h) continue;

        wm_focus(w);
        if (y < w->y + WM_TITLE_H) {
            if (in_button(w, 16, x, y)) {           // kapat
                if (w->on_close) w->on_close(w);
                else wm_destroy(w);
            } else if (in_button(w, 36, x, y)) {    // küçült
                if (!(w->flags & WIN_NO_MINIMIZE)) wm_hide(w);
            } else if (in_button(w, 56, x, y)) {    // büyüt / eski boyut
                wm_toggle_maximize(w);
            } else if (!w->maximized) {             // sürüklemeye başla
                dragging = w;
                drag_dx = x - w->x;
                drag_dy = y - w->y;
            }
        } else if (w->on_mouse) {                   // içerik alanı: uygulamaya ilet
            pressed = w;
            w->on_mouse(w, x - w->x - 1, y - w->y - WM_TITLE_H, mouse_buttons, 0);
        }
        return;
    }
}

void wm_wheel(int delta) {
    if (!delta) return;
    int64_t x = mouse_x, y = mouse_y;
    for (int i = zcount - 1; i >= 0; i--) {
        struct window *w = z[i];
        if (!w->visible || x < w->x || x >= w->x + w->w || y < w->y || y >= w->y + w->h) continue;
        if (w->on_wheel && y >= w->y + WM_TITLE_H) w->on_wheel(w, x - w->x - 1, y - w->y - WM_TITLE_H, delta);
        return;
    }
}

void wm_mouse(int64_t x, int64_t y, uint8_t buttons) {
    bool left = buttons & MOUSE_LEFT, was_left = mouse_buttons & MOUSE_LEFT;

    if (x != mouse_x || y != mouse_y) {
        wm_invalidate((struct rect){ mouse_x, mouse_y, CUR_W, CUR_H });
        mouse_x = x;
        mouse_y = y;
        wm_invalidate((struct rect){ mouse_x, mouse_y, CUR_W, CUR_H });
    }
    mouse_buttons = buttons;

    if (left && !was_left && overlay && x >= ov_x && x < ov_x + overlay->w && y >= ov_y && y < ov_y + overlay->h) {
        if (ov_click) ov_click();
    } else if (left && !was_left) click(x, y);
    else if (!left) {
        dragging = NULL;
        if (pressed && was_left && pressed->on_mouse)
            pressed->on_mouse(pressed, x - pressed->x - 1, y - pressed->y - WM_TITLE_H, buttons, 1);
        pressed = NULL;
    } else if (pressed && pressed->on_mouse) {
        pressed->on_mouse(pressed, x - pressed->x - 1, y - pressed->y - WM_TITLE_H, buttons, 2);
    }

    if (dragging) move_window(dragging, x - drag_dx, y - drag_dy);
}
