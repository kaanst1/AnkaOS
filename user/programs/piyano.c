// Piyano: iki oktav (Do4 - Do6). Fareyle tuşa tıkla ya da klavyeyle çal:
//   beyaz tuşlar: a s d f g h j k l ş i   (Do4 .. Fa5)
//   siyah tuşlar: w e   t y u   o p       (Do#4 .. Re#5)
// Boşluk: gam çal, Esc: çık.
#include "anka.h"

#define W 700
#define H 250
#define TOP 46
#define WHITE_N 15
#define WK (W / WHITE_N)
#define BK (WK * 6 / 10)
#define BH ((H - TOP) * 6 / 10)

// Do4'ten itibaren yarım ses frekansları (Hz)
static const int freq[25] = { 262, 277, 294, 311, 330, 349, 370, 392, 415, 440, 466, 494,
                              523, 554, 587, 622, 659, 698, 740, 784, 831, 880, 932, 988, 1047 };
static const char *names[12] = { "Do", "Do#", "Re", "Re#", "Mi", "Fa", "Fa#", "Sol", "Sol#", "La", "La#", "Si" };
// Beyaz tuş i -> yarım ses; siyah tuşun yarım sesi (beyaz tuşun sağında, yoksa -1)
static const int white_semi[WHITE_N] = { 0, 2, 4, 5, 7, 9, 11, 12, 14, 16, 17, 19, 21, 23, 24 };
static const int black_after[WHITE_N] = { 1, 3, -1, 6, 8, 10, -1, 13, 15, -1, 18, 20, 22, -1, -1 };

static struct canvas cv;
static int win;
static int lit = -1;                 // vurgulanan yarım ses
static uint64_t lit_until;
static char status[128] = "Tuşlara tıkla ya da klavyeyle çal (a s d f g h j k l ş i / w e t y u o p)";

static void play(int semi) {
    if (semi < 0 || semi > 24) return;
    ses_ton(freq[semi], 600, 45, DALGA_SINUS, 0);
    ses_ton(freq[semi] * 2, 300, 10, DALGA_SINUS, 0);     // hafif üst harmonik: daha dolgun
    lit = semi;
    lit_until = uptime_ms() + 250;
    snprintf(status, sizeof status, "%s%d  (%d Hz)", names[semi % 12], 4 + semi / 12, freq[semi]);
}

static int key_to_semi(uint32_t k) {
    switch (k) {
    case 'a': return 0;  case 'w': return 1;  case 's': return 2;  case 'e': return 3;
    case 'd': return 4;  case 'f': return 5;  case 't': return 6;  case 'g': return 7;
    case 'y': return 8;  case 'h': return 9;  case 'u': return 10; case 'j': return 11;
    case 'k': return 12; case 'o': return 13; case 'l': return 14; case 'p': return 15;
    case 0x15F: case ';': return 16;                     // ş (US: ;)
    case 'i': case '\'': return 17;                      // i (Türkçe Q'da ş'nin sağı)
    }
    return -1;
}

static int hit(int x, int y) {
    if (y < TOP) return -1;
    if (y < TOP + BH)                                    // önce siyah tuşlar (üstte)
        for (int i = 0; i < WHITE_N; i++) {
            if (black_after[i] < 0) continue;
            int bx = (i + 1) * WK - BK / 2;
            if (x >= bx && x < bx + BK) return black_after[i];
        }
    int i = x / WK;
    return i >= 0 && i < WHITE_N ? white_semi[i] : -1;
}

static void draw(void) {
    cv_fill(&cv, 0, 0, W, H, 0x1B1D2A);
    cv_text(&cv, 10, 6, "Piyano", 0xF48C06, 1);
    cv_text(&cv, 10, 24, status, 0x8D8B85, 1);
    cv_fill(&cv, W - 70, 8, 60, 22, 0x2B2D42);
    cv_text(&cv, W - 56, 11, "Gam", 0xE0DED4, 1);
    bool on = lit >= 0 && uptime_ms() < lit_until;
    for (int i = 0; i < WHITE_N; i++) {
        int x = i * WK;
        bool l = on && white_semi[i] == lit;
        cv_fill(&cv, x + 1, TOP, WK - 2, H - TOP - 2, l ? 0xFFD166 : 0xF4F1EA);
        if (white_semi[i] % 12 == 0) {
            char n[8];
            snprintf(n, sizeof n, "Do%d", 4 + white_semi[i] / 12);
            cv_text(&cv, x + (WK - cv_text_width(n, 1)) / 2, H - 24, n, 0x5C5E6E, 1);
        }
    }
    for (int i = 0; i < WHITE_N; i++) {
        if (black_after[i] < 0) continue;
        int bx = (i + 1) * WK - BK / 2;
        bool l = on && black_after[i] == lit;
        cv_fill(&cv, bx, TOP, BK, BH, l ? 0xF48C06 : 0x14151F);
    }
    win_draw(win, cv.px, W, H);
}

int main(void) {
    if (!ses_var()) printf("Uyarı: ses kartı yok, tuşlar sessiz çalacak\n");
    win = win_create(W, H, "Piyano");
    if (win < 0 || !cv_init(&cv, W, H)) { printf("Pencere açılamadı\n"); return 1; }
    bool redraw = true, was_lit = false;
    for (;;) {
        if (redraw) { draw(); redraw = false; }
        struct win_event ev;
        if (!win_event(win, &ev, 50)) {
            bool now_lit = lit >= 0 && uptime_ms() < lit_until;
            if (was_lit && !now_lit) redraw = true;              // vurguyu söndür
            was_lit = now_lit;
            continue;
        }
        redraw = true;
        was_lit = true;
        if (ev.type == EV_CLOSE) return 0;
        if (ev.type == EV_DOWN) {
            if (ev.b < TOP && ev.a >= W - 70) {
                for (int i = 0; i < 8; i++) ses_ton(freq[white_semi[i]], 220, 40, DALGA_SINUS, (uint32_t)i * 230);
                for (int i = 6; i >= 0; i--) ses_ton(freq[white_semi[i]], 220, 40, DALGA_SINUS, (uint32_t)(14 - i) * 230);
                snprintf(status, sizeof status, "Do majör gam");
            } else {
                play(hit(ev.a, ev.b));
            }
        } else if (ev.type == EV_KEY) {
            uint32_t k = (uint32_t)ev.a;
            if (k == 27) return 0;
            if (k == ' ') {
                for (int i = 0; i < 8; i++) ses_ton(freq[white_semi[i]], 220, 40, DALGA_SINUS, (uint32_t)i * 230);
                snprintf(status, sizeof status, "Do majör gam");
            } else {
                play(key_to_semi(k));
            }
        }
    }
}
