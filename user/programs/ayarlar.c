// Ayarlar: iki sayfa.
//   Genel: duvar kağıdı, ses seviyesi, klavye düzeni, saat farkı, saniye gösterimi. Her değişiklik
//     hemen uygulanır ve /sistem/ayarlar.txt'ye kaydedilir (kernel: SYS_SETTING). Terminalden: ayar
//   Zamanlanmış görevler: zamanla görevlerini listeler (sonraki çalışma), açar/kapatır, siler, ekler.
//     Dosya /sistem/zamanla.txt; servis değişikliği kendisi fark eder. Terminalden: zamanla
// Fare ile kullanılır; Esc kapatır. "ayarlar gorevler" doğrudan ikinci sayfayı açar.
// Görevler sayfasında klavye: yazılanlar seçili alana, Tab alan değiştirir, Enter ekler,
// yukarı/aşağı görev seçer, Delete seçili görevi siler (iki kez), Ctrl+K açar/kapatır.
#include "anka.h"
#include "zamanlama.h"

#define W 560
#define H 480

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
static char status[128];
static int page;                        // 0 genel, 1 zamanlanmış görevler

// Görevler sayfası
static struct zgorev gorev[ZG_MAX];
static int ngorev, sel = -1, top_row, confirm = -1;   // confirm: "Sil" bir kez basılmış satır
static long servis;
static char f_zaman[64], f_komut[200];
static int focus;                       // 0 zaman, 1 komut
static char son_calisma[160];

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
#define TAB_Y 12
#define TAB1_X (W - 20 - 250)
#define TAB2_X (W - 20 - 140)
#define ROW_Y0 88
#define ROW_H 44
#define NROWS 5
#define DEL_X 480
#define FORM_Y 362
#define ZF_X 20
#define ZF_W 150
#define KF_X 180
#define KF_W 290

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

static void draw_general(void) {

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
}

// ---- zamanlanmış görevler -------------------------------------------------------------

// Metni genişliğe sığdır: sığmazsa sonu "..." (UTF-8 karakter sınırında keser)
static void fit(const char *s, int maxw, char *out, size_t n) {
    snprintf(out, n, "%s", s);
    if (cv_text_width(out, 1) <= maxw) return;
    size_t len = strlen(out);
    while (len > 0) {
        do len--; while (len > 0 && (out[len] & 0xC0) == 0x80);
        if (len + 4 > n) continue;
        memcpy(out + len, "...", 4);
        if (cv_text_width(out, 1) <= maxw) return;
    }
}

static void load_tasks(void) {
    ngorev = zg_yukle(gorev, ZG_MAX);
    servis = zg_servis_pid();
    if (sel >= ngorev) sel = ngorev - 1;
    if (confirm >= ngorev) confirm = -1;
    if (top_row > ngorev - NROWS) top_row = ngorev - NROWS > 0 ? ngorev - NROWS : 0;
    // Günlükteki son çalıştırma başlığı: "[tarih] komut"
    son_calisma[0] = 0;
    static char b[40000];                       // günlük en fazla ~32 KiB (zamanla kırpar)
    long n = file_read(ZG_GUNLUK, b, sizeof b - 1);
    if (n <= 0) return;
    b[n] = 0;
    char *last = b[0] == '[' ? b : NULL;
    for (char *p = b; (p = strchr(p, '\n')); p++) if (p[1] == '[') last = p + 1;
    if (!last) return;
    char *e = strchr(last, '\n');
    if (e) *e = 0;
    snprintf(son_calisma, sizeof son_calisma, "%s", last);
}

// Satırı yeniden okuyup aynı metinli görevi bul (dosya arada terminalden değişmiş olabilir)
static int find_task(const char *line, bool kapali) {
    load_tasks();
    for (int i = 0; i < ngorev; i++) if (!strcmp(gorev[i].line, line) && gorev[i].kapali == kapali) return i;
    snprintf(status, sizeof status, "Görev listesi değişmiş, yeniden yüklendi");
    return -1;
}

static void save_tasks(const char *what) {
    if (zg_kaydet(gorev, ngorev)) snprintf(status, sizeof status, "%s", what);
    else snprintf(status, sizeof status, "Kaydedilemedi: %s", zg_hata);
    load_tasks();
}

static void toggle_task(int i) {
    char line[ZG_SATIR];
    snprintf(line, sizeof line, "%s", gorev[i].line);
    if ((i = find_task(line, gorev[i].kapali)) < 0) return;
    gorev[i].kapali = !gorev[i].kapali;
    save_tasks(gorev[i].kapali ? "Görev kapatıldı" : "Görev açıldı");
}

static void delete_task(int i) {
    if (confirm != i) {                 // ilk basış: onay iste
        confirm = i;
        snprintf(status, sizeof status, "Silmek için yeniden basın");
        return;
    }
    confirm = -1;
    char line[ZG_SATIR];
    snprintf(line, sizeof line, "%s", gorev[i].line);
    if ((i = find_task(line, gorev[i].kapali)) < 0) return;
    for (int k = i; k < ngorev - 1; k++) gorev[k] = gorev[k + 1];
    ngorev--;
    save_tasks("Görev silindi");
}

static void add_task(void) {
    char line[ZG_SATIR + 8];
    snprintf(line, sizeof line, "%s %s", f_zaman, f_komut);
    struct zgorev o;
    if (!f_zaman[0]) { snprintf(status, sizeof status, "Zaman boş (ör. */10 * * * *, @her 5dk)"); focus = 0; return; }
    if (!zg_ayristir(line, &o, true)) { snprintf(status, sizeof status, "Eklenmedi: %s", zg_hata); return; }
    load_tasks();
    if (ngorev >= ZG_MAX) { snprintf(status, sizeof status, "En fazla %d görev olabilir", ZG_MAX); return; }
    gorev[ngorev++] = o;
    char when[64];
    zg_tarif(&o, zg_simdi(), when, sizeof when);
    char msg[96];
    snprintf(msg, sizeof msg, "Görev eklendi (%s)", when);
    save_tasks(msg);
    sel = ngorev - 1;
    if (sel >= top_row + NROWS) top_row = sel - NROWS + 1;
    f_zaman[0] = f_komut[0] = 0;
    focus = 0;
}

static void text_field(int x, int y, int w, const char *text, bool focused, const char *placeholder) {
    cv_fill(&cv, x, y, w, 28, focused ? C_ANKA : C_BTN);
    cv_fill(&cv, x + 1, y + 1, w - 2, 26, C_PANEL);
    if (!text[0] && !focused) { cv_text(&cv, x + 8, y + 6, placeholder, C_DIM, 1); return; }
    // Sığmazsa sonunu göster
    const char *s = text;
    while (cv_text_width(s, 1) > w - 24) { s++; while ((*s & 0xC0) == 0x80) s++; }
    int tw = cv_text(&cv, x + 8, y + 6, s, C_TEXT, 1);
    if (focused) cv_fill(&cv, x + 8 + tw + 1, y + 6, 2, 16, C_ANKA);
}

static void draw_tasks(void) {
    char b[160], t[160];
    snprintf(b, sizeof b, "Görevler (%d)", ngorev);
    section(ROW_Y0 - 28, b);
    cv_disc(&cv, 170, ROW_Y0 - 20, 5, servis ? 0x4CC36A : 0xE05A47);
    cv_text(&cv, 182, ROW_Y0 - 28, servis ? "Servis çalışıyor" : "Servis çalışmıyor (terminalde: zamanla -d &)", C_DIM, 1);
    if (ngorev > NROWS) {
        snprintf(b, sizeof b, "%d-%d", top_row + 1, top_row + NROWS);
        cv_text(&cv, W - 20 - cv_text_width(b, 1), ROW_Y0 - 28, b, C_DIM, 1);
    }
    if (!ngorev)
        cv_text(&cv, 20, ROW_Y0 + 12, "Henüz görev yok. Aşağıdan ekleyebilirsiniz.", C_DIM, 1);
    uint64_t now = zg_simdi();
    for (int r = 0; r < NROWS && top_row + r < ngorev; r++) {
        int i = top_row + r, y = ROW_Y0 + r * ROW_H;
        const struct zgorev *o = &gorev[i];
        if (i == sel) cv_fill(&cv, 12, y, W - 24, ROW_H - 4, C_PANEL);
        // Açık/kapalı kutusu
        cv_fill(&cv, 20, y + 10, 20, 20, o->kapali ? C_BTN : C_ANKA);
        if (!o->kapali) cv_text(&cv, 26, y + 12, "x", C_BG, 1);
        fit(o->line, DEL_X - 60, t, sizeof t);
        cv_text(&cv, 52, y + 2, t, o->kapali ? C_DIM : C_TEXT, 1);
        zg_tarif(o, now, b, sizeof b);
        cv_text(&cv, 52, y + 20, b, C_DIM, 1);
        button(DEL_X, y + 6, 60, 28, confirm == i ? "Emin?" : "Sil", confirm == i);
    }
    if (ngorev > NROWS) {               // kaydırma düğmeleri
        button(W - 20 - 70, ROW_Y0 + NROWS * ROW_H, 32, 22, "<", false);
        button(W - 20 - 32, ROW_Y0 + NROWS * ROW_H, 32, 22, ">", false);
    }

    section(FORM_Y - 40, "Yeni görev");
    cv_text(&cv, ZF_X, FORM_Y - 20, "Zaman", C_DIM, 1);
    cv_text(&cv, KF_X, FORM_Y - 20, "Komut (kabukla çalışır)", C_DIM, 1);
    text_field(ZF_X, FORM_Y, ZF_W, f_zaman, focus == 0, "*/10 * * * *");
    text_field(KF_X, FORM_Y, KF_W, f_komut, focus == 1, "echo merhaba");
    button(DEL_X, FORM_Y, 60, 28, "Ekle", false);
    cv_text(&cv, 20, FORM_Y + 36, "Ör: 0 9 * * 1-5 (dk sa gün ay hgünü), @her 5dk, @acilis", C_DIM, 1);
    int lw = cv_text(&cv, 20, FORM_Y + 58, "Son çalışma:", C_ANKA, 1) + 28;
    fit(son_calisma[0] ? son_calisma : "henüz çalışmadı", W - 20 - lw, t, sizeof t);
    cv_text(&cv, lw, FORM_Y + 58, t, C_DIM, 1);
}

static void draw(void) {
    cv_fill(&cv, 0, 0, W, H, C_BG);
    cv_text(&cv, 20, 12, "Ayarlar", C_TEXT, 2);
    button(TAB1_X, TAB_Y, 100, 28, "Genel", page == 0);
    button(TAB2_X, TAB_Y, 120, 28, "Görevler", page == 1);
    if (page == 0) draw_general();
    else draw_tasks();
    cv_fill(&cv, 0, H - 26, W, 26, C_PANEL);
    const char *hint = page == 0 ? "Değişiklikler hemen uygulanır ve kaydedilir"
                                 : "Görevleri zamanla servisi çalıştırır; çıktılar: zamanla gunluk";
    cv_text(&cv, 20, H - 21, status[0] ? status : hint, status[0] ? C_TEXT : C_DIM, 1);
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

static void set_page(int p) {
    page = p;
    status[0] = 0;
    if (p == 1) load_tasks();
}

static void click_tasks(int x, int y) {
    if (y >= ROW_Y0 && y < ROW_Y0 + NROWS * ROW_H) {
        int i = top_row + (y - ROW_Y0) / ROW_H;
        if (i >= ngorev) return;
        if (inside(x, y, DEL_X, ROW_Y0 + (i - top_row) * ROW_H + 6, 60, 28)) { sel = i; delete_task(i); return; }
        confirm = -1;
        sel = i;
        if (x < 48) toggle_task(i);
        return;
    }
    confirm = -1;
    if (ngorev > NROWS && inside(x, y, W - 90, ROW_Y0 + NROWS * ROW_H, 70, 22)) {
        top_row += x < W - 52 ? -NROWS : NROWS;
        if (top_row > ngorev - NROWS) top_row = ngorev - NROWS;
        if (top_row < 0) top_row = 0;
        return;
    }
    if (inside(x, y, ZF_X, FORM_Y, ZF_W, 28)) focus = 0;
    else if (inside(x, y, KF_X, FORM_Y, KF_W, 28)) focus = 1;
    else if (inside(x, y, DEL_X, FORM_Y, 60, 28)) add_task();
}

static void field_key(uint32_t k) {
    char *f = focus ? f_komut : f_zaman;
    size_t cap = focus ? sizeof f_komut : sizeof f_zaman, len = strlen(f);
    if (k == '\b') {
        while (len > 0 && (f[len - 1] & 0xC0) == 0x80) len--;
        if (len > 0) len--;
        f[len] = 0;
        return;
    }
    if (k < 32 || k >= 0xE000 || len + 4 >= cap) return;
    f[len + (size_t)utf8_put(f + len, k)] = 0;
}

static void key_tasks(uint32_t k) {
    if (k != TUS_SIL) confirm = -1;
    if (k == '\t') { focus = !focus; return; }
    if (k == '\n' || k == '\r') { add_task(); return; }
    if (k == TUS_YUKARI || k == TUS_ASAGI) {
        if (!ngorev) return;
        sel = sel < 0 ? 0 : sel + (k == TUS_YUKARI ? -1 : 1);
        if (sel < 0) sel = 0;
        if (sel >= ngorev) sel = ngorev - 1;
        if (sel < top_row) top_row = sel;
        if (sel >= top_row + NROWS) top_row = sel - NROWS + 1;
        return;
    }
    if (k == TUS_SIL) { if (sel >= 0) delete_task(sel); return; }
    if (k == 11) { if (sel >= 0) toggle_task(sel); return; }      // Ctrl+K
    field_key(k);
}

static void click(int x, int y) {
    if (inside(x, y, TAB1_X, TAB_Y, 100, 28)) { set_page(0); return; }
    if (inside(x, y, TAB2_X, TAB_Y, 120, 28)) { set_page(1); return; }
    if (page == 1) { click_tasks(x, y); return; }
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

int main(int argc, char **argv) {
    win = win_create(W, H, "Ayarlar");
    if (win < 0 || !cv_init(&cv, W, H)) { eprintf("Pencere açılamadı\n"); return 1; }
    load();
    if (argc > 1 && (!strcmp(argv[1], "gorevler") || !strcmp(argv[1], "görevler"))) set_page(1);
    for (int idle = 0;; ) {
        draw();
        struct win_event ev;
        if (!win_event(win, &ev, 500)) {             // saat önizlemesi için yarım saniyede bir çiz
            if (page == 1 && ++idle % 4 == 0) load_tasks();   // terminalden yapılan değişiklikler
            continue;
        }
        if (ev.type == EV_CLOSE) return 0;
        if (ev.type == EV_DOWN) { status[0] = 0; click(ev.a, ev.b); }
        else if (ev.type == EV_KEY && page == 1 && ev.a != 27) { status[0] = 0; key_tasks((uint32_t)ev.a); }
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
