#pragma once
#include <stdint.h>
#include <stdbool.h>

#define MOUSE_LEFT   0x01
#define MOUSE_RIGHT  0x02
#define MOUSE_MIDDLE 0x04

struct mouse_state {
    int64_t x, y;       // ekran koordinatı (ekrana kırpılmış)
    uint8_t buttons;    // MOUSE_* bitleri
    int wheel;          // son okumadan beri tekerlek adımı (pozitif: aşağı / kullanıcıya doğru)
};

bool mouse_init(uint32_t screen_w, uint32_t screen_h); // fare yoksa false
// Son okumadan beri değişiklik varsa true döner ve durumu doldurur.
bool mouse_poll(struct mouse_state *out);
void mouse_debug(uint64_t *seen, uint64_t *dropped, uint64_t *packets);
bool mouse_has_wheel(void);                           // PS/2 fare tekerlekli (IntelliMouse) kipte mi
void mouse_inject(int dx, int dy, int wheel, uint8_t buttons);   // USB fare (wheel pozitif: aşağı)
