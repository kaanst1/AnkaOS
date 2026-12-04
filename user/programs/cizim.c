// Çizim: fareyle boyama. Üstteki çubuktan renk ve fırça seç; Temizle / Kaydet.
// Tuşlar: 1-8 renk, + / - fırça, C temizle, S kaydet (/ev/cizim.ppm), Esc çık.
#include "anka.h"

#define W 480
#define H 340
#define BAR 32
#define DOSYA "/ev/cizim.ppm"

static const uint32_t palette[8] = { 0x101018, 0xFFFFFF, 0xEF476F, 0xF48C06, 0xFFD166, 0x06D6A0, 0x4CC9F0, 0x7B2CBF };
static const int sizes[3] = { 2, 5, 10 };
static struct canvas cv;
static int win, color = 0, size_i = 1, last_x = -1, last_y = -1;
static char status[64] = "Fareyle çiz";

static void draw_bar(void) {
    cv_fill(&cv, 0, 0, W, BAR, 0x2B2D42);
    for (int i = 0; i < 8; i++) {
        cv_fill(&cv, 8 + i * 26, 6, 20, 20, i == color ? 0xFFFFFF : 0x14151F);
        cv_fill(&cv, 10 + i * 26, 8, 16, 16, palette[i]);
    }
    for (int i = 0; i < 3; i++) {
        int x = 226 + i * 24;
        cv_fill(&cv, x, 6, 20, 20, i == size_i ? 0x4CC9F0 : 0x14151F);
        cv_disc(&cv, x + 10, 16, sizes[i] / 2 + 1, 0xE0DED4);
    }
    cv_fill(&cv, 304, 6, 64, 20, 0x14151F);
    cv_text(&cv, 308, 8, "Temizle", 0xE0DED4, 1);
    cv_fill(&cv, 374, 6, 56, 20, 0x14151F);
    cv_text(&cv, 380, 8, "Kaydet", 0xE0DED4, 1);
    cv_fill(&cv, 0, H - 18, W, 18, 0x14151F);
    cv_text(&cv, 6, H - 17, status, 0x8D8B85, 1);
}

static void clear(void) {
    cv_fill(&cv, 0, BAR, W, H - BAR - 18, 0xF4F1EA);
    snprintf(status, sizeof status, "Temizlendi");
}

static void brush(int x, int y) {
    if (y - sizes[size_i] < BAR || y + sizes[size_i] >= H - 18) return;
    cv_disc(&cv, x, y, sizes[size_i], palette[color]);
}

static void line(int x0, int y0, int x1, int y1) {   // hızlı harekette boşluk kalmasın
    int dx = x1 - x0, dy = y1 - y0;
    int steps = (dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy) ? (dx < 0 ? -dx : dx) : (dy < 0 ? -dy : dy);
    if (steps == 0) { brush(x0, y0); return; }
    for (int i = 0; i <= steps; i++) brush(x0 + dx * i / steps, y0 + dy * i / steps);
}

static void save(void) {
    int ch = H - BAR - 18;
    size_t hdr_len = 0;
    char hdr[32];
    hdr_len = (size_t)snprintf(hdr, sizeof hdr, "P6\n%d %d\n255\n", W, ch);
    size_t total = hdr_len + (size_t)W * (size_t)ch * 3;
    uint8_t *buf = malloc(total);
    if (!buf) { snprintf(status, sizeof status, "Bellek yetersiz"); return; }
    memcpy(buf, hdr, hdr_len);
    uint8_t *p = buf + hdr_len;
    for (int y = BAR; y < BAR + ch; y++)
        for (int x = 0; x < W; x++) {
            uint32_t c = cv.px[y * W + x];
            *p++ = (uint8_t)(c >> 16); *p++ = (uint8_t)(c >> 8); *p++ = (uint8_t)c;
        }
    long r = file_write(DOSYA, buf, total, false);
    free(buf);
    snprintf(status, sizeof status, r < 0 ? "Kaydedilemedi" : "Kaydedildi: %s (%d x %d)", DOSYA, W, ch);
}

static void click_bar(int x) {
    if (x >= 8 && x < 8 + 8 * 26) color = (x - 8) / 26;
    else if (x >= 226 && x < 226 + 3 * 24) size_i = (x - 226) / 24;
    else if (x >= 304 && x < 368) clear();
    else if (x >= 374 && x < 430) save();
}

int main(void) {
    win = win_create(W, H, "Çizim");
    if (win < 0 || !cv_init(&cv, W, H)) { printf("Pencere açılamadı\n"); return 1; }
    clear();
    snprintf(status, sizeof status, "Fareyle çiz. 1-8 renk, +/- fırça, C temizle, S kaydet, Esc çık");
    bool dirty = true;
    for (;;) {
        if (dirty) { draw_bar(); win_draw(win, cv.px, W, H); dirty = false; }
        struct win_event ev;
        if (!win_event(win, &ev, 1000)) continue;
        switch (ev.type) {
        case EV_CLOSE: return 0;
        case EV_DOWN:
            if (ev.b < BAR) click_bar(ev.a);
            else { brush(ev.a, ev.b); last_x = ev.a; last_y = ev.b; }
            dirty = true;
            break;
        case EV_MOVE:
            if (last_x >= 0) { line(last_x, last_y, ev.a, ev.b); last_x = ev.a; last_y = ev.b; dirty = true; }
            break;
        case EV_UP:
            last_x = last_y = -1;
            break;
        case EV_KEY: {
            uint32_t k = (uint32_t)ev.a;
            if (k == 27) return 0;
            if (k >= '1' && k <= '8') color = (int)(k - '1');
            if ((k == '+' || k == '*') && size_i < 2) size_i++;
            if (k == '-' && size_i > 0) size_i--;
            if (k == 'c' || k == 'C') clear();
            if (k == 's' || k == 'S') save();
            dirty = true;
            break;
        }
        }
    }
}
