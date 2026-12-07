#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "gfx.h"

#define WM_TITLE_H  28
#define WM_TOPBAR_H 28

#define WIN_RESIZABLE   (1u << 0)   // büyüt düğmesi çalışır
#define WIN_NO_MINIMIZE (1u << 1)

struct window;
typedef void (*win_event_fn)(struct window *w);

struct window {
    char title[40];
    int64_t x, y, w, h;             // dış çerçeve (başlık çubuğu dahil), ekran koordinatı
    struct surface *client;         // içerik alanı (uygulama buraya çizer)
    uint32_t flags;
    bool visible;
    bool maximized;
    int64_t saved_x, saved_y, saved_w, saved_h;
    win_event_fn on_close;          // NULL ise pencere yok edilir
    win_event_fn on_resize;         // client surface yeniden oluşturuldu
    // İçerik alanına fare olayı: kind 0 = bas, 1 = bırak, 2 = sürükle (koordinatlar içerik alanına göre)
    void (*on_mouse)(struct window *w, int64_t x, int64_t y, uint8_t buttons, int kind);
    void (*on_wheel)(struct window *w, int64_t x, int64_t y, int delta);   // delta > 0: aşağı
    void *data;
};

// Arka plan surface'ı (duvar kağıdı + üst çubuk) ui tarafından çizilir.
bool wm_init(struct surface *background);

struct window *wm_create(const char *title, int64_t x, int64_t y, int64_t client_w, int64_t client_h,
                         uint32_t flags);
void wm_destroy(struct window *w);
void wm_show(struct window *w);     // görünür yap + öne getir
void wm_hide(struct window *w);
void wm_focus(struct window *w);    // öne getir
bool wm_is_focused(const struct window *w);
void wm_toggle_maximize(struct window *w);
int wm_count(void);

// Ekranın değişen bölgesini bildir / pencere içeriğinin değişen bölgesini bildir
void wm_invalidate(struct rect r);
void wm_invalidate_client(struct window *w, int64_t x, int64_t y, int64_t cw, int64_t ch);
void wm_flush(void);                // birikmiş değişiklikleri ekrana yansıt

// Fare: konum + düğmeler. Üst çubuğa tıklanırsa topbar_click çağrılır.
void wm_mouse(int64_t x, int64_t y, uint8_t buttons);
void wm_wheel(int delta);               // fare tekerleği: imlecin altındaki pencereye
void wm_mouse_pos(int64_t *x, int64_t *y);
void wm_set_topbar_handler(void (*fn)(int64_t x));
void wm_set_change_handler(void (*fn)(void));   // pencere açıldı/kapandı/odak değişti
struct window *wm_focused(void);   // öndeki görünür pencere (yoksa NULL)
// Üst katman (ör. bildirim): pencerelerin üstüne, imlecin altına çizilir; odak almaz.
// s = NULL kaldırır. Üzerine tıklanırsa on_click çağrılır (tıklama pencerelere geçmez).
void wm_set_overlay(struct surface *s, int64_t x, int64_t y, void (*on_click)(void));
