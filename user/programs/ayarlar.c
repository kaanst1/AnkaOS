// Ayarlar: duvar kağıdı, ses seviyesi, klavye düzeni, saat farkı, saniye gösterimi.
// Her değişiklik hemen uygulanır ve /sistem/ayarlar.txt'ye kaydedilir (kernel: SYS_SETTING).
// Fare ile kullanılır; Esc kapatır. Aynı ayarlar terminalden: ayar [ad [değer]]
#include "anka.h"

#define W 560
#define H 424

#define C_BG     0x1B1D2A
#define C_PANEL  0x23263A
#define C_TEXT   0xE0DED4
#define C_DIM    0x8D8B85
#define C_ANKA   0xF48C06
#define C_BTN    0x2B2D42
#define C_BTN_ON 0x3A3D5C

// kernel/src/ui.c'deki temalarla aynı (ad, üst, alt)
static const struct { const char *name, *label; uint32_t top, bottom; } walls[] = {
    { "anka",  "Anka",  0x1B1F3B, 0xE85D04 },
    { "gece",  "Gece",  0x070814, 0x2B2D6E },
    { "deniz", "Deniz", 0x03256C, 0x2BB3C0 },
    { "orman", "Orman", 0x0F2417, 0x5A8F3C },
    { "gri",   "Gri",   0x2B2D42, 0x6C6F85 },
};
#define NWALL 5

static struct canvas cv;
static int win;
static char wall[24], keyb[24], secs[24];
static int volume, offset_min;          // offset: dakika
static bool dragging;
static char status[96];

// ---- yerleşim ---------------------------------------------------------------------
#define SW_X0 20
#define SW_Y 80
#define SW_W 96
#define SW_H 60
#define SW_GAP 10
#define SL_X 20
#define SL_Y 210
#define SL_W 400
#define BTN_TEST_X 440
#define KB_Y 274
#define OFF_Y 340
#define SEC_Y 384

static bool inside(int x, int y, int rx, int ry, int rw, int rh) { return x >= rx && x < rx + rw && y >= ry && y < ry + rh; }

static uint32_t lerp(uint32_t a, uint32_t b, int t, int n) {
    uint32_t r = 0;
    for (int sh = 0; sh <= 16; sh += 8) {
        int ca = (int)(a >> sh & 0xFF), cb = (int)(b >> sh & 0xFF);
        r |= (uint32_t)(ca + (cb - ca) * t / n) << sh;
    }
    return r;
}

static void offset_str(int m, char *out, size_t n) {
    if (m == 0) { snprintf(out, n, "0"); return; }
    int a = m < 0 ? -m : m;
    if (a % 60) snprintf(out, n, "%c%d:%02d", m < 0 ? '-' : '+', a / 60, a % 60);
    else snprintf(out, n, "%c%d", m < 0 ? '-' : '+', a / 60);
}

static int parse_offset(const char *s) {
    bool neg = *s == '-';
    if (*s == '+' || *s == '-') s++;
    int h = 0, m = 0;
    while (*s >= '0' && *s <= '9') h = h * 10 + (*s++ - '0');
    if (*s == ':') { s++; while (*s >= '0' && *s <= '9') m = m * 10 + (*s++ - '0'); }
    return (neg ? -1 : 1) * (h * 60 + m);
}

static void load(void) {
    char v[24];
    ayar_al("duvar", wall, sizeof wall);
    ayar_al("klavye", keyb, sizeof keyb);
    ayar_al("saniye", secs, sizeof secs);
    if (ayar_al("ses", v, sizeof v) == 0) volume = atoi(v);
    if (ayar_al("saat_farki", v, sizeof v) == 0) offset_min = parse_offset(v);
}

static void set(const char *key, const char *val, const char *what) {
    int r = ayar_yaz(key, val);
    if (r == 0) snprintf(status, sizeof status, "%s: kaydedildi", what);
    else snprintf(status, sizeof status, "%s: kaydedilemedi (%d)", what, r);
    load();
}

// ---- çizim ------------------------------------------------------------------------

static void button(int x, int y, int w, int h, const char *label, bool on) {
    cv_fill(&cv, x, y, w, h, on ? C_BTN_ON : C_BTN);
    if (on) cv_fill(&cv, x, y + h - 2, w, 2, C_ANKA);
    cv_text(&cv, x + (w - cv_text_width(label, 1)) / 2, y + (h - 16) / 2, label, on ? C_TEXT : C_DIM, 1);
}

static void section(int y, const char *title) {
    cv_text(&cv, 20, y, title, C_ANKA, 1);
}

static void draw(void) {
    cv_fill(&cv, 0, 0, W, H, C_BG);
    cv_text(&cv, 20, 12, "Ayarlar", C_TEXT, 2);
    cv_text(&cv, 150, 22, status[0] ? status : "Değişiklikler hemen uygulanır ve kaydedilir", C_DIM, 1);

    // Duvar kağıdı
    section(SW_Y - 22, "Duvar kağıdı");
    for (int i = 0; i < NWALL; i++) {
        int x = SW_X0 + i * (SW_W + SW_GAP);
        bool sel = !strcmp(wall, walls[i].name);
        if (sel) cv_fill(&cv, x - 3, SW_Y - 3, SW_W + 6, SW_H + 6, C_ANKA);
        for (int y = 0; y < SW_H; y++) cv_fill(&cv, x, SW_Y + y, SW_W, 1, lerp(walls[i].top, walls[i].bottom, y, SW_H));
        cv_text(&cv, x + (SW_W - cv_text_width(walls[i].label, 1)) / 2, SW_Y + SW_H + 6, walls[i].label, sel ? C_TEXT : C_DIM, 1);
    }

    // Ses
    char v[32];
    snprintf(v, sizeof v, "Ses seviyesi  %%%d", volume);
    section(SL_Y - 26, v);
    cv_fill(&cv, SL_X, SL_Y, SL_W, 8, C_BTN);
    cv_fill(&cv, SL_X, SL_Y, SL_W * volume / 100, 8, C_ANKA);
    cv_disc(&cv, SL_X + SL_W * volume / 100, SL_Y + 4, 9, C_TEXT);
    button(BTN_TEST_X, SL_Y - 10, 100, 28, ses_var() ? "Dene" : "Ses yok", false);

    // Klavye
    section(KB_Y - 24, "Klavye düzeni");
    button(20, KB_Y, 140, 28, "Türkçe Q", !strcmp(keyb, "tr"));
    button(170, KB_Y, 140, 28, "US (İngilizce)", !strcmp(keyb, "us"));

    // Saat farkı
    section(OFF_Y - 24, "Saat farkı");
    button(20, OFF_Y, 32, 28, "-", false);
    offset_str(offset_min, v, sizeof v);
    char shown[40];
    snprintf(shown, sizeof shown, "%s saat", v);
    cv_text(&cv, 60 + (90 - cv_text_width(shown, 1)) / 2, OFF_Y + 6, shown, C_TEXT, 1);
    button(158, OFF_Y, 32, 28, "+", false);
    struct anka_time t;
    get_time(&t);
    snprintf(shown, sizeof shown, "Saat şimdi %02u:%02u:%02u", t.hour, t.minute, t.second);
    cv_text(&cv, 210, OFF_Y + 6, shown, C_DIM, 1);

    // Saniye
    bool on = !strcmp(secs, "evet");
    cv_fill(&cv, 20, SEC_Y, 20, 20, on ? C_ANKA : C_BTN);
    if (on) cv_text(&cv, 26, SEC_Y + 2, "x", C_BG, 1);
    cv_text(&cv, 50, SEC_Y + 2, "Üst çubuktaki saatte saniyeyi göster", C_TEXT, 1);

    win_draw(win, cv.px, W, H);
}

// ---- olaylar ------------------------------------------------------------------------

static int slider_value(int x) {
    int v = (x - SL_X) * 100 / SL_W;
    return v < 0 ? 0 : v > 100 ? 100 : v;
}

static void commit_volume(void) {
    char v[8];
    snprintf(v, sizeof v, "%d", volume);
    set("ses", v, "Ses seviyesi");
}

static void click(int x, int y) {
    for (int i = 0; i < NWALL; i++)
        if (inside(x, y, SW_X0 + i * (SW_W + SW_GAP), SW_Y, SW_W, SW_H + 24)) {
            set("duvar", walls[i].name, "Duvar kağıdı");
            return;
        }
    if (inside(x, y, SL_X - 10, SL_Y - 12, SL_W + 20, 32)) {
        dragging = true;
        volume = slider_value(x);
        return;
    }
    if (inside(x, y, BTN_TEST_X, SL_Y - 10, 100, 28)) {
        ses_ton(660, 120, 60, DALGA_SINUS, 0);
        ses_ton(880, 160, 60, DALGA_SINUS, 130);
        return;
    }
    if (inside(x, y, 20, KB_Y, 140, 28)) { set("klavye", "tr", "Klavye"); return; }
    if (inside(x, y, 170, KB_Y, 140, 28)) { set("klavye", "us", "Klavye"); return; }
    int step = 0;
    if (inside(x, y, 20, OFF_Y, 32, 28)) step = -30;
    if (inside(x, y, 158, OFF_Y, 32, 28)) step = 30;
    if (step) {
        int m = offset_min + step;
        if (m < -12 * 60 || m > 14 * 60) return;
        char v[16];
        offset_str(m, v, sizeof v);
        set("saat_farki", v, "Saat farkı");
        return;
    }
    if (inside(x, y, 20, SEC_Y, 340, 22)) set("saniye", strcmp(secs, "evet") ? "evet" : "hayir", "Saniye");
}

int main(void) {
    win = win_create(W, H, "Ayarlar");
    if (win < 0 || !cv_init(&cv, W, H)) { eprintf("Pencere açılamadı\n"); return 1; }
    load();
    for (;;) {
        draw();
        struct win_event ev;
        if (!win_event(win, &ev, 500)) continue;     // saat önizlemesi için yarım saniyede bir çiz
        if (ev.type == EV_CLOSE) return 0;
        if (ev.type == EV_DOWN) { status[0] = 0; click(ev.a, ev.b); }
        else if (ev.type == EV_MOVE && dragging) volume = slider_value(ev.a);
        else if (ev.type == EV_UP && dragging) { dragging = false; commit_volume(); }
        else if (ev.type == EV_KEY) {
            uint32_t k = (uint32_t)ev.a;
            if (k == 27) return 0;
            if ((k == TUS_SOL || k == TUS_SAG) && !dragging) {
                volume += k == TUS_SOL ? -5 : 5;
                volume = volume < 0 ? 0 : volume > 100 ? 100 : volume;
                commit_volume();
            }
        }
    }
}
