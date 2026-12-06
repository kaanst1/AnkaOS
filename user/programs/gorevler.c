// Görev Yöneticisi: çalışan görevler (işlemci yüzdesi, bellek), işlemci geçmişi grafiği, bellek
// kullanımı; seçili programı sonlandırma. Saniyede bir yenilenir.
// Fare: satıra tıkla seç, sütun başlığına tıkla sırala (ikinci tık ters çevirir), "Sonlandır" (iki kez).
// Bellek: programın adres alanındaki sayfalar (kod, veri, yığın, sayfa tabloları); kernel görevlerinde "-".
// Klavye: ↑/↓/PgUp/PgDn/Home/End seç, harf yaz: adı o harflerle başlayan göreve atla,
// Delete sonlandır (iki kez: "Emin?"), Ctrl+K kernel görevlerini göster/gizle, Esc kapat.
#include "anka.h"

#define W 560
#define H 440

#define C_BG     0x1B1D2A
#define C_PANEL  0x23263A
#define C_TEXT   0xE0DED4
#define C_DIM    0x8D8B85
#define C_ANKA   0xF48C06
#define C_BTN    0x2B2D42
#define C_BTN_ON 0x3A3D5C
#define C_SEL    0x3A3D5C
#define C_GRAPH  0x06D6A0
#define C_RED    0xEF476F

#define MAXT     64
#define HIST     60            // grafik: son 60 saniye

// yerleşim
#define BOX_Y    12
#define BOX_H    96
#define G_X      20            // işlemci kutusu
#define G_W      300
#define M_X      336           // bellek kutusu
#define M_W      204
#define HEAD_Y   120
#define ROW_Y0   142
#define ROW_H    22
#define NROWS    10
#define BAR_Y    (H - 40)
#define KILL_X   (W - 20 - 120)
#define KILL_W   120

// sütunlar: x, genişlik, sağa yaslı mı
enum { COL_AD, COL_PID, COL_DURUM, COL_CPU, COL_BELLEK, NCOL };
static const struct { const char *label; int x, w; bool right; } cols[NCOL] = {
    { "Ad",     20,  150, false },
    { "PID",    170, 50,  true  },
    { "Durum",  240, 110, false },
    { "İşlemci", 350, 80, true  },
    { "Bellek", 440, 100, true  },
};

struct row {
    long id;
    char name[24];
    int state;
    bool user;
    uint64_t cpu_ms, mem_kb;
    int pct10;                 // son saniyedeki işlemci kullanımı, binde (tek çekirdeğe göre)
};

static struct canvas cv;
static int win;
static struct row rows[MAXT];
static int nrows;
static long sel_id = -1, confirm_id = -1;
static int top;
static int sort_col = COL_PID;
static bool sort_desc, show_kernel = true;
static char status[128];
static char typed[24];
static uint64_t typed_ms;

static int hist[HIST], nhist;  // toplam işlemci kullanımı (binde)
static uint64_t mem_used, mem_total, uptime, cpus = 1;

// önceki örnek (yüzde hesabı için)
static struct { long id; uint64_t cpu_ms; } prev[MAXT];
static int nprev;
static uint64_t prev_up;

static bool inside(int x, int y, int rx, int ry, int rw, int rh) { return x >= rx && x < rx + rw && y >= ry && y < ry + rh; }
static bool is_idle(const char *n) { return !strncmp(n, "idle", 4); }

static int cmp_rows(const struct row *a, const struct row *b) {
    int r = 0;
    switch (sort_col) {
    case COL_AD:     r = strcmp(a->name, b->name); break;
    case COL_DURUM:  r = a->state - b->state; break;
    case COL_CPU:    r = a->pct10 - b->pct10; if (!r) r = a->cpu_ms < b->cpu_ms ? -1 : a->cpu_ms > b->cpu_ms; break;
    case COL_BELLEK: r = a->mem_kb < b->mem_kb ? -1 : a->mem_kb > b->mem_kb; break;
    default: break;
    }
    if (!r) r = a->id < b->id ? -1 : a->id > b->id;
    return sort_desc ? -r : r;
}

static void sort_rows(void) {
    for (int i = 1; i < nrows; i++) {                 // ekleme sıralaması (en fazla 64 satır)
        struct row t = rows[i];
        int j = i - 1;
        while (j >= 0 && cmp_rows(&rows[j], &t) > 0) { rows[j + 1] = rows[j]; j--; }
        rows[j + 1] = t;
    }
}

static int sel_index(void) {
    for (int i = 0; i < nrows; i++) if (rows[i].id == sel_id) return i;
    return -1;
}

static void keep_visible(void) {
    int i = sel_index();
    if (i >= 0) {
        if (i < top) top = i;
        if (i >= top + NROWS) top = i - NROWS + 1;
    }
    if (top > nrows - NROWS) top = nrows - NROWS;
    if (top < 0) top = 0;
}

static void sample(void) {
    static struct anka_task t[MAXT];
    struct anka_sysinfo si;
    sysinfo(&si);
    long n = ps(t, MAXT);
    if (n < 0) n = 0;
    uint64_t up = si.uptime_ms, dt = up - prev_up;
    cpus = si.cpus ? si.cpus : 1;
    mem_used = si.mem_used;
    mem_total = si.mem_total;
    uptime = up;

    uint64_t busy = 0;
    nrows = 0;
    for (long i = 0; i < n; i++) {
        uint64_t d = 0;
        bool seen = false;
        for (int k = 0; k < nprev; k++)
            if (prev[k].id == (long)t[i].id) { d = t[i].cpu_ms - prev[k].cpu_ms; seen = true; break; }
        if (!seen) d = 0;
        if (is_idle(t[i].name)) continue;
        busy += d;
        if (!t[i].is_user && !show_kernel) continue;
        struct row *r = &rows[nrows++];
        r->id = (long)t[i].id;
        snprintf(r->name, sizeof r->name, "%s", t[i].name);
        r->state = (int)t[i].state;
        r->user = t[i].is_user;
        r->cpu_ms = t[i].cpu_ms;
        r->mem_kb = t[i].mem_kb;
        int p = prev_up && dt ? (int)(d * 1000 / dt) : 0;
        r->pct10 = p > 1000 ? 1000 : p;
    }
    if (prev_up && dt) {
        int total = (int)(busy * 1000 / (dt * cpus));
        if (total > 1000) total = 1000;
        if (nhist == HIST) { memmove(hist, hist + 1, sizeof hist[0] * (HIST - 1)); nhist--; }
        hist[nhist++] = total;
    }
    nprev = 0;
    for (long i = 0; i < n && nprev < MAXT; i++) { prev[nprev].id = (long)t[i].id; prev[nprev].cpu_ms = t[i].cpu_ms; nprev++; }
    prev_up = up;
    sort_rows();
    if (sel_index() < 0) { sel_id = -1; confirm_id = -1; }
    keep_visible();
}

// ---- çizim ------------------------------------------------------------------------
static void text_right(int xr, int y, const char *s, uint32_t c) { cv_text(&cv, xr - cv_text_width(s, 1), y, s, c, 1); }

static void button(int x, int y, int w, int h, const char *label, bool on, uint32_t fg) {
    cv_fill(&cv, x, y, w, h, on ? C_BTN_ON : C_BTN);
    cv_text(&cv, x + (w - cv_text_width(label, 1)) / 2, y + (h - 16) / 2, label, fg, 1);
}

static void pct_text(char *b, size_t n, int p10) { snprintf(b, n, "%d,%d %%", p10 / 10, p10 % 10); }

static void draw_cpu(void) {
    cv_fill(&cv, G_X, BOX_Y, G_W, BOX_H, C_PANEL);
    char b[64], p[16];
    pct_text(p, sizeof p, nhist ? hist[nhist - 1] : 0);
    cv_text(&cv, G_X + 10, BOX_Y + 6, "İşlemci", C_ANKA, 1);
    snprintf(b, sizeof b, "%s  (%lu çekirdek)", p, cpus);
    text_right(G_X + G_W - 10, BOX_Y + 6, b, C_TEXT);
    // grafik alanı: sağdan sola, en yeni en sağda
    int gx = G_X + 10, gy = BOX_Y + 28, gw = G_W - 20, gh = BOX_H - 36;
    cv_fill(&cv, gx, gy, gw, gh, C_BG);
    for (int q = 1; q < 4; q++) cv_fill(&cv, gx, gy + gh * q / 4, gw, 1, C_BTN);
    int bw = gw / HIST;                                // 4 px
    for (int i = 0; i < nhist; i++) {
        int x = gx + gw - (nhist - i) * bw;
        int h = hist[i] * gh / 1000;
        if (hist[i] > 0 && h < 1) h = 1;
        cv_fill(&cv, x, gy + gh - h, bw - 1, h, C_GRAPH);
    }
}

static void draw_mem(void) {
    cv_fill(&cv, M_X, BOX_Y, M_W, BOX_H, C_PANEL);
    char b[64];
    cv_text(&cv, M_X + 10, BOX_Y + 6, "Bellek", C_ANKA, 1);
    snprintf(b, sizeof b, "%lu / %lu MiB", mem_used >> 20, mem_total >> 20);
    cv_text(&cv, M_X + 10, BOX_Y + 28, b, C_TEXT, 1);
    int bw = M_W - 20, fill = mem_total ? (int)(mem_used * (uint64_t)bw / mem_total) : 0;
    if (fill < 2) fill = 2;
    cv_fill(&cv, M_X + 10, BOX_Y + 50, bw, 8, C_BTN);
    cv_fill(&cv, M_X + 10, BOX_Y + 50, fill, 8, C_ANKA);
    uint64_t s = uptime / 1000;
    snprintf(b, sizeof b, "Açık: %02lu:%02lu:%02lu", s / 3600, s / 60 % 60, s % 60);
    cv_text(&cv, M_X + 10, BOX_Y + 70, b, C_DIM, 1);
}

static const char *state_name(int s) {
    static const char *n[] = { "hazır", "çalışıyor", "uyuyor", "bitti", "askıda" };
    return s >= 0 && s < 5 ? n[s] : "?";
}

static void draw_table(void) {
    cv_fill(&cv, 20, HEAD_Y, W - 40, ROW_H, C_PANEL);
    for (int c = 0; c < NCOL; c++) {
        bool on = sort_col == c;
        int tw = cv_text_width(cols[c].label, 1) + (on ? 12 : 0);
        int x = cols[c].right ? cols[c].x + cols[c].w - 8 - tw : cols[c].x + 8;
        cv_text(&cv, x, HEAD_Y + 3, cols[c].label, on ? C_TEXT : C_DIM, 1);
        if (on)                                        // sıralama oku (yazı tipinde ok yok): 7 px üçgen
            for (int r = 0; r < 4; r++) {
                int ry = sort_desc ? HEAD_Y + 9 + r : HEAD_Y + 12 - r;
                cv_fill(&cv, x + tw - 7 + r, ry, 7 - 2 * r, 1, C_ANKA);
            }
    }
    for (int r = 0; r < NROWS && top + r < nrows; r++) {
        const struct row *t = &rows[top + r];
        int y = ROW_Y0 + r * ROW_H;
        bool sel = t->id == sel_id;
        if (sel) cv_fill(&cv, 20, y, W - 40, ROW_H, C_SEL);
        uint32_t fg = t->user ? C_TEXT : C_DIM;
        char b[32];
        cv_text(&cv, cols[COL_AD].x + 8, y + 3, t->name, sel ? C_TEXT : fg, 1);
        snprintf(b, sizeof b, "%ld", t->id);
        text_right(cols[COL_PID].x + cols[COL_PID].w - 8, y + 3, b, fg);
        cv_text(&cv, cols[COL_DURUM].x + 8, y + 3, state_name(t->state), t->state == 1 ? C_GRAPH : fg, 1);
        pct_text(b, sizeof b, t->pct10);
        text_right(cols[COL_CPU].x + cols[COL_CPU].w - 8, y + 3, b, t->pct10 >= 500 ? C_ANKA : fg);
        if (t->mem_kb >= 10240) snprintf(b, sizeof b, "%lu,%lu MiB", t->mem_kb / 1024, t->mem_kb % 1024 * 10 / 1024);
        else if (t->mem_kb) snprintf(b, sizeof b, "%lu KiB", t->mem_kb);
        else snprintf(b, sizeof b, "-");
        text_right(cols[COL_BELLEK].x + cols[COL_BELLEK].w - 8, y + 3, b, fg);
    }
    // kaydırma göstergesi
    if (nrows > NROWS) {
        int th = NROWS * ROW_H, bh = th * NROWS / nrows, by = ROW_Y0 + th * top / nrows;
        cv_fill(&cv, W - 24, by, 3, bh, C_DIM);
    }
}

static void draw(void) {
    cv_fill(&cv, 0, 0, W, H, C_BG);
    draw_cpu();
    draw_mem();
    draw_table();
    cv_fill(&cv, 0, BAR_Y - 8, W, 1, C_PANEL);
    int i = sel_index();
    bool can = i >= 0 && rows[i].user;
    button(KILL_X, BAR_Y, KILL_W, 28, confirm_id >= 0 && confirm_id == sel_id ? "Emin?" : "Sonlandır", can,
           !can ? C_DIM : confirm_id == sel_id ? C_RED : C_TEXT);
    button(KILL_X - 10 - 150, BAR_Y, 150, 28, show_kernel ? "Kernel: görünür" : "Kernel: gizli", show_kernel, C_TEXT);
    char b[160];
    if (status[0]) snprintf(b, sizeof b, "%s", status);
    else snprintf(b, sizeof b, "%d görev", nrows);
    cv_text(&cv, 20, BAR_Y + 6, b, status[0] ? C_ANKA : C_DIM, 1);
    win_draw(win, cv.px, W, H);
}

// ---- eylemler ---------------------------------------------------------------------
static void select_index(int i) {
    if (!nrows) return;
    if (i < 0) i = 0;
    if (i >= nrows) i = nrows - 1;
    if (rows[i].id != sel_id) confirm_id = -1;
    sel_id = rows[i].id;
    keep_visible();
}

static void kill_selected(void) {
    int i = sel_index();
    if (i < 0) { snprintf(status, sizeof status, "Önce bir görev seçin"); return; }
    struct row *r = &rows[i];
    if (!r->user) { snprintf(status, sizeof status, "%s bir kernel görevi, sonlandırılamaz", r->name); confirm_id = -1; return; }
    if (r->id == getpid()) { snprintf(status, sizeof status, "Kapatmak için Esc"); confirm_id = -1; return; }
    if (confirm_id != r->id) { confirm_id = r->id; snprintf(status, sizeof status, "%s (%ld) sonlandırılsın mı? Tekrar basın", r->name, r->id); return; }
    confirm_id = -1;
    if (kill(r->id) < 0) snprintf(status, sizeof status, "%s sonlandırılamadı", r->name);
    else snprintf(status, sizeof status, "%s (%ld) sonlandırıldı", r->name, r->id);
}

static void click(int x, int y) {
    if (inside(x, y, 20, HEAD_Y, W - 40, ROW_H)) {
        for (int c = 0; c < NCOL; c++)
            if (x >= cols[c].x && x < cols[c].x + cols[c].w) {
                if (sort_col == c) sort_desc = !sort_desc;
                else { sort_col = c; sort_desc = c == COL_CPU || c == COL_BELLEK; }   // çok kullananlar üstte
                sort_rows();
                keep_visible();
            }
        return;
    }
    if (inside(x, y, 20, ROW_Y0, W - 40, NROWS * ROW_H)) {
        int i = top + (y - ROW_Y0) / ROW_H;
        if (i < nrows) { status[0] = 0; select_index(i); }
        return;
    }
    if (inside(x, y, KILL_X, BAR_Y, KILL_W, 28)) { kill_selected(); return; }
    if (inside(x, y, KILL_X - 160, BAR_Y, 150, 28)) { show_kernel = !show_kernel; nprev = 0; prev_up = 0; sample(); }
}

static void type_char(uint32_t k) {
    char b[8];
    int n = utf8_put(b, k);
    uint64_t now = uptime_ms();
    size_t l = now - typed_ms > 1000 ? 0 : strlen(typed);    // 1 sn duraklama: yeni arama
    typed_ms = now;
    if (l + (size_t)n >= sizeof typed) return;
    memcpy(typed + l, b, (size_t)n);
    typed[l + (size_t)n] = '\0';
    for (int pass = 0; pass < 2; pass++)            // önce sıradaki satırlardan, sonra baştan
        for (int i = 0; i < nrows; i++) {
            int j = (sel_index() + (pass ? 0 : 1) + i) % nrows;
            if (j < 0) j = 0;
            if (!strncmp(rows[j].name, typed, strlen(typed))) { select_index(j); status[0] = 0; return; }
        }
    snprintf(status, sizeof status, "\"%s\" ile başlayan görev yok", typed);
}

static bool key(uint32_t k) {
    int i = sel_index();
    switch (k) {
    case 27: return false;
    case TUS_YUKARI: select_index(i < 0 ? 0 : i - 1); break;
    case TUS_ASAGI: select_index(i + 1); break;
    case TUS_SAYFA_YUKARI: select_index(i - NROWS); break;
    case TUS_SAYFA_ASAGI: select_index(i < 0 ? NROWS - 1 : i + NROWS); break;
    case TUS_BAS: select_index(0); break;
    case TUS_SON: select_index(nrows - 1); break;
    case TUS_SIL: kill_selected(); return true;
    case 11:                                       // Ctrl+K
        show_kernel = !show_kernel; nprev = 0; prev_up = 0; sample(); break;
    default:
        if (k >= ' ' && k < 0xE000) { type_char(k); return true; }
        return true;
    }
    status[0] = 0;
    return true;
}

int main(void) {
    win = win_create(W, H, "Görev Yöneticisi");
    if (win < 0 || !cv_init(&cv, W, H)) { eprintf("Pencere açılamadı\n"); return 1; }
    sample();
    uint64_t next = uptime_ms() + 1000;
    for (;;) {
        draw();
        uint64_t now = uptime_ms();
        struct win_event ev;
        if (now >= next || !win_event(win, &ev, (uint32_t)(next - now))) {
            if (uptime_ms() >= next) { sample(); next = uptime_ms() + 1000; }
            continue;
        }
        if (ev.type == EV_CLOSE) return 0;
        if (ev.type == EV_DOWN) click(ev.a, ev.b);
        else if (ev.type == EV_KEY && !key((uint32_t)ev.a)) return 0;
    }
}
