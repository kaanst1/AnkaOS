// Dosyalar: pencereli dosya yöneticisi.
//   dosyalar [klasör]
// Oklar seç, Enter / çift tık aç (klasöre gir, /bin'deki programı çalıştır, dosyayı düzenleyicide aç),
// Backspace üst klasör, Ctrl+N yeni klasör, Delete sil (onay ister), Esc çık.
#include "anka.h"

#define W 560
#define H 420
#define BAR 30
#define STATUS_H 20
#define ROW 20
#define ROWS ((H - BAR - STATUS_H - 4) / ROW)
#define MAX_ENT 256
#define MAX_CHILD 16

#define C_BG     0x1B1D2A
#define C_BAR    0x2B2D42
#define C_TEXT   0xE0DED4
#define C_DIM    0x8D8B85
#define C_SEL    0x3A3D5C
#define C_DIR    0xF48C06
#define C_FILE   0x4CC9F0
#define C_PROG   0x06D6A0
#define C_WARN   0xEF476F

static struct anka_dirent ent[MAX_ENT];
static int n_ent, sel, top;
static char cwd[128];
static char msg[128];
static struct canvas cv;
static int win;
static bool confirm_delete;
static bool naming;                 // yeni klasör adı giriliyor
static char input[64];
static int input_len;
static long children[MAX_CHILD];    // başlattığımız programlar (bitince kayıtlarını topla)
static uint64_t last_click_time;
static int last_click_row = -1;

static void set_msg(const char *m) { snprintf(msg, sizeof msg, "%s", m); }

static void join(char *out, size_t n, const char *dir, const char *name) {
    snprintf(out, n, "%s%s%s", dir, dir[strlen(dir) - 1] == '/' ? "" : "/", name);
}

static int cmp_ent(const struct anka_dirent *a, const struct anka_dirent *b) {
    if (a->type != b->type) return a->type == 1 ? -1 : 1;     // klasörler önce
    return strcmp(a->name, b->name);
}

static void load(void) {
    long n = readdir(cwd, ent, MAX_ENT);
    if (n < 0) { n_ent = 0; snprintf(msg, sizeof msg, "Okunamadı: %s", cwd); return; }
    n_ent = (int)n;
    for (int i = 1; i < n_ent; i++) {                          // ekleme sıralaması (az eleman)
        struct anka_dirent t = ent[i];
        int j = i - 1;
        while (j >= 0 && cmp_ent(&t, &ent[j]) < 0) { ent[j + 1] = ent[j]; j--; }
        ent[j + 1] = t;
    }
    if (sel >= n_ent) sel = n_ent ? n_ent - 1 : 0;
    if (sel < 0) sel = 0;
}

static void go(const char *dir) {
    snprintf(cwd, sizeof cwd, "%s", dir);
    sel = top = 0;
    confirm_delete = false;
    load();
    snprintf(msg, sizeof msg, "%d öğe", n_ent);
}

static void go_up(void) {
    if (!strcmp(cwd, "/")) return;
    char prev[64];
    int i = (int)strlen(cwd) - 1;
    while (i > 0 && cwd[i] != '/') i--;
    snprintf(prev, sizeof prev, "%s", cwd + i + 1);
    cwd[i == 0 ? 1 : i] = 0;
    go(cwd);
    for (int k = 0; k < n_ent; k++) if (!strcmp(ent[k].name, prev)) sel = k;   // geldiğimiz klasörü seç
}

static void remember_child(long pid) {
    for (int i = 0; i < MAX_CHILD; i++) if (!children[i]) { children[i] = pid; return; }
}

static void reap(void) {
    for (int i = 0; i < MAX_CHILD; i++)
        if (children[i] && wait_pid(children[i], false) != E_CALISIYOR) children[i] = 0;
}

static bool ends_with(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !strcmp(s + a - b, suf);
}

static void open_selected(void) {
    if (!n_ent) return;
    struct anka_dirent *e = &ent[sel];
    char p[192];
    join(p, sizeof p, cwd, e->name);
    if (e->type == 1) { go(p); return; }
    long pid;
    if (!strcmp(cwd, "/bin")) {                                  // program: çalıştır
        char *argv[] = { e->name };
        pid = spawn(p, argv, 1);
        snprintf(msg, sizeof msg, pid < 0 ? "Başlatılamadı: %s" : "Başlatıldı: %s (çıktısı terminalde)", e->name);
    } else if (ends_with(e->name, ".ppm")) {
        snprintf(msg, sizeof msg, "Resim dosyası: %s (%lu bayt)", e->name, (unsigned long)e->size);
        return;
    } else {                                                      // metin: düzenleyicide aç
        char *argv[] = { "duzenle", p };
        pid = spawn("/bin/duzenle", argv, 2);
        snprintf(msg, sizeof msg, pid < 0 ? "Düzenleyici açılamadı" : "Düzenleyicide açıldı: %s", e->name);
    }
    if (pid > 0) remember_child(pid);
}

static void delete_selected(void) {
    if (!n_ent) return;
    struct anka_dirent *e = &ent[sel];
    if (!confirm_delete) {
        confirm_delete = true;
        snprintf(msg, sizeof msg, "%s silinsin mi? Onay için tekrar Delete", e->name);
        return;
    }
    confirm_delete = false;
    char p[192];
    join(p, sizeof p, cwd, e->name);
    int r = unlink(p, e->type == 1);
    char name[64];
    snprintf(name, sizeof name, "%s", e->name);
    load();
    snprintf(msg, sizeof msg, r < 0 ? "Silinemedi: %s" : "Silindi: %s", name);
}

static void make_dir(void) {
    naming = false;
    if (!input_len) return;
    char p[192];
    join(p, sizeof p, cwd, input);
    int r = mkdir(p, false);
    load();
    for (int k = 0; k < n_ent; k++) if (!strcmp(ent[k].name, input)) sel = k;
    snprintf(msg, sizeof msg, r < 0 ? "Oluşturulamadı: %s" : "Klasör oluşturuldu: %s", input);
}

static void fmt_size(char *out, size_t n, uint64_t b) {
    if (b < 1024) snprintf(out, n, "%lu B", (unsigned long)b);
    else if (b < 1024 * 1024) snprintf(out, n, "%lu KiB", (unsigned long)(b / 1024));
    else snprintf(out, n, "%lu.%lu MiB", (unsigned long)(b >> 20), (unsigned long)((b * 10 >> 20) % 10));
}

static void draw(void) {
    cv_fill(&cv, 0, 0, W, H, C_BG);
    // Araç çubuğu: Yukarı düğmesi + yol
    cv_fill(&cv, 0, 0, W, BAR, C_BAR);
    cv_fill(&cv, 6, 5, 60, 20, C_BG);
    cv_text(&cv, 14, 7, "Yukarı", C_TEXT, 1);
    cv_fill(&cv, 72, 5, 92, 20, C_BG);
    cv_text(&cv, 78, 7, "Yeni klasör", C_TEXT, 1);
    cv_text(&cv, 176, 7, cwd, C_DIR, 1);

    if (sel < top) top = sel;
    if (sel >= top + ROWS) top = sel - ROWS + 1;
    for (int r = 0; r < ROWS && top + r < n_ent; r++) {
        int i = top + r, y = BAR + 2 + r * ROW;
        struct anka_dirent *e = &ent[i];
        if (i == sel) cv_fill(&cv, 0, y, W, ROW, C_SEL);
        bool prog = !strcmp(cwd, "/bin") && e->type == 0;
        uint32_t col = e->type == 1 ? C_DIR : prog ? C_PROG : C_FILE;
        // Simge: klasör sekmeli dikdörtgen, dosya köşeli kâğıt
        if (e->type == 1) { cv_fill(&cv, 10, y + 5, 7, 3, col); cv_fill(&cv, 10, y + 7, 16, 10, col); }
        else { cv_fill(&cv, 12, y + 3, 12, 15, col); cv_fill(&cv, 20, y + 3, 4, 4, C_BG); }
        cv_text(&cv, 34, y + 2, e->name, C_TEXT, 1);
        char size[24];
        if (e->type == 1) snprintf(size, sizeof size, "klasör");
        else fmt_size(size, sizeof size, e->size);
        cv_text(&cv, W - 200 - cv_text_width(size, 1), y + 2, size, C_DIM, 1);
        if (e->mtime) {
            struct anka_time t;
            unix_to_time(e->mtime, &t);
            char d[24];
            snprintf(d, sizeof d, "%02u.%02u.%04u %02u:%02u", t.day, t.month, t.year, t.hour, t.minute);
            cv_text(&cv, W - 8 - cv_text_width(d, 1), y + 2, d, C_DIM, 1);
        }
    }
    if (!n_ent) cv_text(&cv, 34, BAR + 10, "(boş klasör)", C_DIM, 1);

    cv_fill(&cv, 0, H - STATUS_H, W, STATUS_H, C_BAR);
    if (naming) {
        char st[96];
        snprintf(st, sizeof st, "Yeni klasör adı: %s_", input);
        cv_text(&cv, 6, H - STATUS_H + 2, st, C_DIR, 1);
    } else {
        cv_text(&cv, 6, H - STATUS_H + 2, msg, confirm_delete ? C_WARN : C_DIM, 1);
    }
    win_draw(win, cv.px, W, H);
}

static void name_key(uint32_t k) {
    if (k == 27) { naming = false; set_msg("Vazgeçildi"); return; }
    if (k == '\n') { make_dir(); return; }
    if (k == '\b') {
        while (input_len > 0 && (input[input_len - 1] & 0xC0) == 0x80) input_len--;
        if (input_len > 0) input_len--;
        input[input_len] = 0;
        return;
    }
    if (k < 32 || k >= 0xE000 || k == '/' || input_len + 4 >= (int)sizeof input) return;
    input_len += utf8_put(input + input_len, k);
    input[input_len] = 0;
}

static void start_naming(void) { naming = true; input_len = 0; input[0] = 0; confirm_delete = false; }

int main(int argc, char **argv) {
    char start[128];
    if (argc > 1) snprintf(start, sizeof start, "%s", argv[1]);
    else if (getcwd(start, sizeof start) < 0) snprintf(start, sizeof start, "/");
    win = win_create(W, H, "Dosyalar");
    if (win < 0 || !cv_init(&cv, W, H)) { printf("Pencere açılamadı\n"); return 1; }
    go(start);
    bool redraw = true;
    for (;;) {
        if (redraw) { draw(); redraw = false; }
        struct win_event ev;
        int got = win_event(win, &ev, 500);
        reap();
        if (!got) continue;
        redraw = true;
        if (ev.type == EV_CLOSE) return 0;
        if (ev.type == EV_KEY) {
            uint32_t k = (uint32_t)ev.a;
            if (naming) { name_key(k); continue; }
            if (k != TUS_SIL) confirm_delete = false;
            switch (k) {
            case 27: case 17: return 0;
            case TUS_YUKARI: if (sel > 0) sel--; break;
            case TUS_ASAGI: if (sel + 1 < n_ent) sel++; break;
            case TUS_SAYFA_YUKARI: sel -= ROWS; if (sel < 0) sel = 0; break;
            case TUS_SAYFA_ASAGI: sel += ROWS; if (sel >= n_ent) sel = n_ent - 1; break;
            case TUS_BAS: sel = 0; break;
            case TUS_SON: sel = n_ent - 1; break;
            case '\n': open_selected(); break;
            case '\b': go_up(); break;
            case TUS_SIL: delete_selected(); break;
            case 14: start_naming(); break;                       // Ctrl+N
            case 18: load(); set_msg("Yenilendi"); break;         // Ctrl+R
            }
            if (sel < 0) sel = 0;
        } else if (ev.type == EV_DOWN) {
            confirm_delete = false;
            if (ev.b < BAR) {
                if (ev.a >= 6 && ev.a < 66) go_up();
                else if (ev.a >= 72 && ev.a < 164) start_naming();
                continue;
            }
            int row = (ev.b - BAR - 2) / ROW;
            if (row < 0 || top + row >= n_ent) continue;
            uint64_t now = uptime_ms();
            bool dbl = row == last_click_row && now - last_click_time < 450;
            sel = top + row;
            last_click_row = row;
            last_click_time = now;
            if (dbl) { open_selected(); last_click_row = -1; }
        } else {
            redraw = false;
        }
    }
}
