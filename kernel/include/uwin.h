#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "sched.h"

// Kullanıcı programlarının pencereleri (handle tipi H_WINDOW)
#define UWIN_EV_KEY   1     // a = Unicode tuş
#define UWIN_EV_DOWN  2     // a = x, b = y, c = düğmeler
#define UWIN_EV_UP    3
#define UWIN_EV_MOVE  4
#define UWIN_EV_CLOSE 5     // kapat düğmesine basıldı
#define UWIN_EV_WHEEL 6     // a = x, b = y, c = adım (pozitif: aşağı)

struct uwin_event { uint32_t type; int32_t a, b, c; };

struct uwin;
struct uwin *uwin_create(struct task *owner, int64_t w, int64_t h, const char *title);
void uwin_destroy(struct uwin *u);
bool uwin_draw(struct uwin *u, const uint32_t *pixels, int64_t w, int64_t h);   // pixels doğrulanmış olmalı
int uwin_next_event(struct uwin *u, struct uwin_event *out, uint64_t timeout_ms);  // 1 olay, 0 yok
bool uwin_focused_takes_keys(void);   // öndeki pencere bir program penceresi mi (klavye ona)
void uwin_route_keys(void);           // UI görevi: klavyedeki tuşları öndeki program penceresine aktar
