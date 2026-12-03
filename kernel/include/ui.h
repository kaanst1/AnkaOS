#pragma once
#include <stdbool.h>

#define ANKAOS_VERSION "0.2"

#define UI_COLOR_ANKA 0xF48C06
#define UI_COLOR_TEXT 0xE0DED4

void ui_init(void);         // masaüstü + terminal penceresi (konsolu da başlatır)
bool ui_mouse_init(void);   // fare yoksa false
void ui_poll(void);         // boşta döngülerden çağrılır: fare, pencere sürükleme, saat
void panic_screen(void);
