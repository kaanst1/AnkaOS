// Dosyalar: pencereli dosya yöneticisi.
//   dosyalar [klasör]
// Oklar seç, Enter / çift tık aç (klasöre gir, programı çalıştır, resmi Resim'de, metni Düzenle'de aç),
// Backspace üst klasör, Ctrl+N yeni klasör, Ctrl+E yeniden adlandır, Delete sil (onay ister), Esc çık.
// Ctrl+C kopyala, Ctrl+X kes, Ctrl+V buraya yapıştır (klasörler içleriyle birlikte; ad çakışırsa "ad (2)").
#include "anka.h"

#define W 640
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
static bool naming;                 // ad giriliyor (yeni klasör ya da yeniden adlandırma)
static bool renaming;
static char rename_from[64];
static char clip_path[192];         // kopyala/kes panosu
static bool clip_cut;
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

static bool is_image(const char *n) {
    static const char *ext[] = { ".bmp", ".BMP", ".png", ".PNG", ".ppm", ".PPM", ".jpg", ".JPG", ".jpeg", ".JPEG" };
    for (int i = 0; i < 10; i++) if (ends_with(n, ext[i])) return true;
    return false;
}

static const char *archive_ext(const char *n) {
    static const char *ext[] = { ".tar.gz", ".tgz", ".tar", ".zip", ".gz", ".TAR.GZ", ".TGZ", ".TAR", ".ZIP", ".GZ" };
    for (int i = 0; i < 10; i++) if (ends_with(n, ext[i]) && strlen(n) > strlen(ext[i])) return ext[i];
    return NULL;
}

static void unique_target(char *out, size_t n, const char *dir, const char *name);

static void open_selected(void) {
    if (!n_ent) return;
    struct anka_dirent *e = &ent[sel];
    char p[192];
    join(p, sizeof p, cwd, e->name);
    if (e->type == 1) { go(p); return; }
    long pid;
    if (!strcmp(cwd, "/bin") || !strcmp(cwd, "/programlar")) {  // program: çalıştır
        char *argv[] = { e->name };
        pid = spawn(p, argv, 1);
        snprintf(msg, sizeof msg, pid < 0 ? "Başlatılamadı: %s" : "Başlatıldı: %s (çıktısı terminalde)", e->name);
    } else if (archive_ext(e->name)) {                           // arşiv: yanına aç (Açar), klasöre gir
        char bn[128], target[192];
        snprintf(bn, sizeof bn, "%.*s", (int)(strlen(e->name) - strlen(archive_ext(e->name))), e->name);
        unique_target(target, sizeof target, cwd, bn);
        const char *x = archive_ext(e->name);
        bool single = !strcmp(x, ".gz") || !strcmp(x, ".GZ");           // tek dosya: klasöre değil yanına
        char *argv[] = { "acar", p, target };
        pid = spawn("/bin/acar", argv, single ? 2 : 3);
        long code = pid < 0 ? -1 : wait_pid(pid, true);
        char an[128];
        snprintf(an, sizeof an, "%s", e->name);                 // load/go ent'i yeniden doldurur
        if (code == 0 && single) { load(); snprintf(msg, sizeof msg, "Açıldı: %s", an); }
        else if (code == 0) { go(target); snprintf(msg, sizeof msg, "Açıldı: %s", an); }
        else { load(); snprintf(msg, sizeof msg, pid < 0 ? "Açar başlatılamadı" : "Arşiv açılamadı ya da eksik açıldı (ayrıntı terminalde)"); }
        return;
    } else if (is_image(e->name)) {                              // resim: görüntüleyicide aç
        char *argv[] = { "resim", p };
        pid = spawn("/bin/resim", argv, 2);
        snprintf(msg, sizeof msg, pid < 0 ? "Resim açılamadı" : "Resim'de açıldı: %s", e->name);
    } else {                                                      // metin: düzenleyicide aç
        char *argv[] = { "duzenle", p };
        pid = spawn("/bin/duzenle", argv, 2);
        snprintf(msg, sizeof msg, pid < 0 ? "Düzenleyici açılamadı" : "Düzenleyicide açıldı: %s", e->name);
    }
    if (pid > 0) remember_child(pid);
}

// ---- kopyala / taşı --------------------------------------------------------------

static bool exists(const char *p) { struct anka_stat st; return stat(p, &st) == 0; }

static const char *base_name(const char *p) {
    const char *b = strrchr(p, '/');
    return b ? b + 1 : p;
}

// Kopyalanan dosya/klasör sayısı; < 0 hata
static long copy_tree(const char *src, const char *dst, int depth) {
    struct anka_stat st;
    if (depth > 16 || stat(src, &st) < 0) return -1;
    if (st.type == 1) {
        if (mkdir(dst, false) < 0) return -1;
        struct anka_dirent *list = malloc(MAX_ENT * sizeof *list);
        if (!list) return -1;
        long n = readdir(src, list, MAX_ENT), total = 1;
        for (long i = 0; i < n && total >= 0; i++) {
            char a[192], b[192];
            join(a, sizeof a, src, list[i].name);
            join(b, sizeof b, dst, list[i].name);
            long r = copy_tree(a, b, depth + 1);
            total = r < 0 ? -1 : total + r;
        }
        free(list);
        return total;
    }
    char *buf = malloc(st.size + 1);
    if (!buf) return -1;
    long n = file_read(src, buf, st.size);
    long r = n < 0 ? -1 : file_write(dst, buf, (size_t)n, false);
    free(buf);
    return r < 0 ? -1 : 1;
}

// dir içinde çakışmayan ad: "ad", "ad (2)", "ad (3).txt"...
static void unique_target(char *out, size_t n, const char *dir, const char *name) {
    join(out, n, dir, name);
    if (!exists(out)) return;
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name) dot = name + strlen(name);
    for (int k = 2; k < 1000; k++) {
        char stem[96], nm[96];
        size_t sl = (size_t)(dot - name) < sizeof stem - 1 ? (size_t)(dot - name) : sizeof stem - 1;
        memcpy(stem, name, sl);
        stem[sl] = 0;
        snprintf(nm, sizeof nm, "%s (%d)%s", stem, k, dot);
        join(out, n, dir, nm);
        if (!exists(out)) return;
    }
}

static void select_name(const char *name) {
    for (int k = 0; k < n_ent; k++) if (!strcmp(ent[k].name, name)) sel = k;
}

static void clip_selected(bool cut) {
    if (!n_ent) return;
    join(clip_path, sizeof clip_path, cwd, ent[sel].name);
    clip_cut = cut;
    snprintf(msg, sizeof msg, "%s: %s (Ctrl+V ile hedef klasöre yapıştır)", cut ? "Kesildi" : "Kopyalandı", ent[sel].name);
}

static void paste_here(void) {
    if (!clip_path[0]) { set_msg("Pano boş (önce Ctrl+C ya da Ctrl+X)"); return; }
    if (!exists(clip_path)) { set_msg("Panodaki öğe artık yok"); clip_path[0] = 0; return; }
    size_t sl = strlen(clip_path);
    // Klasör kendi içine (ya da alt klasörüne) kopyalanamaz/taşınamaz
    if (!strncmp(cwd, clip_path, sl) && (cwd[sl] == '/' || cwd[sl] == 0)) { set_msg("Klasör kendi içine yapıştırılamaz"); return; }
    const char *name = base_name(clip_path);
    char dst[192];
    char here[192];
    join(here, sizeof here, cwd, name);
    if (clip_cut && !strcmp(here, clip_path)) { set_msg("Zaten bu klasörde"); clip_path[0] = 0; return; }
    unique_target(dst, sizeof dst, cwd, name);
    long n = copy_tree(clip_path, dst, 0);
    if (n < 0) { snprintf(msg, sizeof msg, "Yapıştırılamadı: %s", name); unlink(dst, true); load(); return; }
    if (clip_cut) {
        if (unlink(clip_path, true) < 0) snprintf(msg, sizeof msg, "Kopyalandı ama kaynak silinemedi: %s", clip_path);
        else snprintf(msg, sizeof msg, "Taşındı: %s (%ld öğe)", base_name(dst), n);
        clip_path[0] = 0;
    } else {
        snprintf(msg, sizeof msg, "Yapıştırıldı: %s (%ld öğe)", base_name(dst), n);
    }
    load();
    select_name(base_name(dst));
}

static void rename_done(void) {
    char from[192], to[192];
    join(from, sizeof from, cwd, rename_from);
    join(to, sizeof to, cwd, input);
    if (!strcmp(rename_from, input)) return;
    if (exists(to)) { snprintf(msg, sizeof msg, "Bu adda bir öğe zaten var: %s", input); return; }
    long n = copy_tree(from, to, 0);           // dosya sistemi "yeniden adlandır" sunmuyor: kopyala + sil
    if (n < 0 || unlink(from, true) < 0) { unlink(to, true); snprintf(msg, sizeof msg, "Yeniden adlandırılamadı: %s", rename_from); load(); return; }
    if (!strcmp(clip_path, from)) clip_path[0] = 0;
    load();
    select_name(input);
    snprintf(msg, sizeof msg, "Yeni ad: %s", input);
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
    if (renaming) { renaming = false; rename_done(); return; }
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
    for (int b = 0; b < 3; b++) {
        static const char *lbl[3] = { "Kopyala", "Kes", "Yapıştır" };
        cv_fill(&cv, 170 + b * 74, 5, 70, 20, C_BG);
        bool dim = b == 2 && !clip_path[0];
        cv_text(&cv, 170 + b * 74 + (70 - cv_text_width(lbl[b], 1)) / 2, 7, lbl[b], dim ? C_DIM : C_TEXT, 1);
    }
    // Yol: sığmazsa baştan kısalt (".../alt/klasör")
    const char *shown = cwd;
    char tmp[140];
    for (const char *c = cwd; cv_text_width(shown, 1) > W - 404 && (c = strchr(c + 1, '/')); ) {
        snprintf(tmp, sizeof tmp, "...%s", c);
        shown = tmp;
    }
    cv_text(&cv, 400, 7, shown, C_DIR, 1);

    if (sel < top) top = sel;
    if (sel >= top + ROWS) top = sel - ROWS + 1;
    for (int r = 0; r < ROWS && top + r < n_ent; r++) {
        int i = top + r, y = BAR + 2 + r * ROW;
        struct anka_dirent *e = &ent[i];
        if (i == sel) cv_fill(&cv, 0, y, W, ROW, C_SEL);
        bool prog = (!strcmp(cwd, "/bin") || !strcmp(cwd, "/programlar")) && e->type == 0;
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
        snprintf(st, sizeof st, "%s: %s_", renaming ? "Yeni ad" : "Yeni klasör adı", input);
        cv_text(&cv, 6, H - STATUS_H + 2, st, C_DIR, 1);
    } else {
        cv_text(&cv, 6, H - STATUS_H + 2, msg, confirm_delete ? C_WARN : C_DIM, 1);
    }
    win_draw(win, cv.px, W, H);
}

static void name_key(uint32_t k) {
    if (k == 27) { naming = renaming = false; set_msg("Vazgeçildi"); return; }
    if (k == '\n') { make_dir(); return; }
    if (k == '\b') {
        while (input_len > 0 && (input[input_len - 1] & 0xC0) == 0x80) input_len--;
        if (input_len > 0) input_len--;
        input[input_len] = 0;
        return;
    }
    if (k == 0x16) {                                   // Ctrl+V: panodaki ilk satır (/ olmadan)
        size_t n;
        char *c = clip_get(&n);
        for (const char *p = c; p && *p && *p != '\n' && *p != '\r'; ) {
            uint32_t cp = utf8_next(&p);
            if (cp >= 32 && cp != '/') name_key(cp);
        }
        free(c);
        return;
    }
    if (k < 32 || k >= 0xE000 || k == '/' || input_len + 4 >= (int)sizeof input) return;
    input_len += utf8_put(input + input_len, k);
    input[input_len] = 0;
}

static void start_naming(void) { naming = true; renaming = false; input_len = 0; input[0] = 0; confirm_delete = false; }

static void start_rename(void) {
    if (!n_ent) return;
    start_naming();
    renaming = true;
    snprintf(rename_from, sizeof rename_from, "%s", ent[sel].name);
    snprintf(input, sizeof input, "%s", ent[sel].name);
    input_len = (int)strlen(input);
}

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
        if (ev.type == EV_WHEEL) {                            // tekerlek: seçimi 3 satır taşı
            sel += ev.c * 3;
            if (sel >= n_ent) sel = n_ent - 1;
            if (sel < 0) sel = 0;
            continue;
        }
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
            case 5: start_rename(); break;                        // Ctrl+E
            case 3: clip_selected(false); break;                  // Ctrl+C
            case 24: clip_selected(true); break;                  // Ctrl+X
            case 22: paste_here(); break;                         // Ctrl+V
            }
            if (sel < 0) sel = 0;
        } else if (ev.type == EV_DOWN) {
            confirm_delete = false;
            if (ev.b < BAR) {
                if (ev.a >= 6 && ev.a < 66) go_up();
                else if (ev.a >= 72 && ev.a < 164) start_naming();
                else if (ev.a >= 170 && ev.a < 240) clip_selected(false);
                else if (ev.a >= 244 && ev.a < 314) clip_selected(true);
                else if (ev.a >= 318 && ev.a < 388) paste_here();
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
