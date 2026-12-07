#pragma once
#include <stdint.h>
#include <stdbool.h>

// Klavyeden gelen olaylar Unicode kod noktası olarak verilir.
// Özel tuşlar Unicode'un "özel kullanım" alanına eşlenir:
#define KEY_UP     0xE000
#define KEY_DOWN   0xE001
#define KEY_LEFT   0xE002
#define KEY_RIGHT  0xE003
#define KEY_HOME   0xE004
#define KEY_END    0xE005
#define KEY_DELETE 0xE006
#define KEY_PGUP   0xE007
#define KEY_PGDN   0xE008
#define KEY_SHIFT_TAB 0xE009
#define KEY_CTRL_TAB  0xE00A
// Ctrl+harf -> 1..26 (Ctrl+C = 3, Ctrl+L = 12)

enum kbd_layout { KBD_LAYOUT_TR_Q, KBD_LAYOUT_US };

void keyboard_init(void);
bool keyboard_has_key(void);
uint32_t keyboard_getkey(void);    // tuş gelene kadar bekler (CPU uyur)
void keyboard_set_layout(enum kbd_layout layout);
enum kbd_layout keyboard_get_layout(void);
bool keyboard_take_ctrl_c(void);   // Ctrl+C basıldıysa true döner ve bayrağı temizler
void keyboard_flush(void);         // bekleyen tuşları at
void keyboard_inject_scancode(uint8_t sc);   // USB klavye: PS/2 set 1 scancode baytı
void keyboard_inject_char(uint32_t c);      // seri konsol: Unicode karakter / KEY_*
