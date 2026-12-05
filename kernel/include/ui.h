#pragma once
#include <stdbool.h>
#include <stdint.h>

#define ANKAOS_VERSION "0.32"

#define UI_COLOR_ANKA 0xF48C06
#define UI_COLOR_TEXT 0xE0DED4

bool ui_init(void);             // masaüstü + pencere yöneticisi + terminal penceresi (konsolu da başlatır)
bool ui_mouse_init(void);       // fare yoksa false
void ui_mouse_present(void);    // USB fare takıldı (sistem monitörü için)
void ui_poll(void);             // boşta döngülerden çağrılır: fare, saat, canlı pencereler
bool ui_terminal_focused(void); // klavye girdisi terminale mi gidiyor? (terminal görünürse evet)
bool ui_open(const char *app);  // "terminal", "sistem", "hakkinda"
void ui_list_windows(void);
void ui_set_wallpaper(const char *name);   // tema adı (settings.c); UI görevi yeniden çizer
void ui_refresh_clock(void);               // saat biçimi/farkı değişti: üst çubuğu yeniden çiz
void panic_screen(void);
void ui_task(void *arg);                // UI görevinin giriş fonksiyonu
uint64_t ui_spawn_demo(bool busy);      // demo penceresi + görevi; görev id (0: hata)
