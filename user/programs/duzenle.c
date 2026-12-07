// Düzenle: pencereli metin düzenleyici.
//   duzenle [dosya]
// Tuşlar: oklar, Home/End, PgUp/PgDn, Delete, Tab (4 boşluk)
//   Ctrl+S kaydet   Ctrl+F ara (Enter: sonraki)   Ctrl+G satıra git
//   Ctrl+Z geri al  Ctrl+Y yinele
//   Ctrl+A tümünü seç   Ctrl+B seçimi başlat (sonra oklarla genişlet)   fareyle sürükleyerek seç
//   Ctrl+C kopyala  Ctrl+X kes (seçim yoksa satırı)  Ctrl+V yapıştır  (Ctrl+K / Ctrl+U: satır kes / yapıştır)
//   Ctrl+Q / Esc çık (kaydedilmemişse iki kez; seçim varsa Esc önce seçimi kaldırır)
// Metin UTF-8 olarak okunur/yazılır (Türkçe karakterler dahil).
//
// Tüm değişiklikler iki temel işlemden geçer: metin ekle / aralık sil. Her biri geri alma
// kaydına yazılır; bir kullanıcı eylemi (ör. seçimin üzerine yapıştırma) bir grup olarak geri alınır.
#include "anka.h"

#define W 720
#define H 480
#define CW 8
#define CH 16
#define GUTTER 48
#define STATUS_H 20
#define COLS ((W - GUTTER - 8) / CW)
#define ROWS ((H - STATUS_H - 4) / CH)
#define MAX_FILE (1 << 20)

#define C_BG      0x1B1D2A
#define C_TEXT    0xE0DED4
#define C_GUTTER  0x14151F
#define C_LINENO  0x5C5E6E
#define C_CURLINE 0x23253A
#define C_CURSOR  0xF48C06
#define C_STATUS  0x2B2D42
#define C_DIM     0x8D8B85
#define C_FOUND   0x4B3B10
#define C_SEL     0x2F4A7A

struct line { uint32_t *c; int len, cap; };

static struct line *L;
static int nlines, lcap;
static int cy, cx;                  // imleç: satır, sütun (kod noktası)
static int top, left;               // kaydırma
static bool dirty, quit_armed;
static char path[128];
static char msg[128];
static struct canvas cv;
static int win;

// Pano: kod noktaları, satır sonları '\n'
static uint32_t *clip;
static int clip_len;
static bool clip_have;   // clip: son kopyalanan (satır yapıştırma bilgisi için); asıl pano sistemde

// Seçim: çapa (ay, ax) ile imleç arası
static bool sel_on, marking, mouse_drag;
static int ay, ax;

// Geri alma
struct op {
    bool ins;               // true: (y,x)'e t eklendi; false: (y,x)'ten t silindi
    int y, x, n;
    uint32_t *t;
    int group;
    int cy0, cx0;           // eylemden önceki imleç
};
#define MAX_UNDO 2000
static struct op undo_st[MAX_UNDO], redo_st[MAX_UNDO];
static int nundo, nredo, group_id;
static bool typing;         // art arda yazılan harfler tek grup
static bool line_paste_pending;   // pano tam bir satır (Ctrl+X/K seçimsiz): satır başına yapıştır

// Durum çubuğundaki giriş (kaydetme adı, arama, satıra git)
enum mode { M_EDIT, M_SAVE_AS, M_FIND, M_GOTO };
static enum mode mode;
static char input[96];
static int input_len;
static char last_find[96];
static bool searching;              // son arama aktif: Enter / Ctrl+F sonrakine gider

// ---- satırlar ----------------------------------------------------------------

static bool line_reserve(struct line *l, int need) {
    if (need <= l->cap) return true;
    int cap = l->cap ? l->cap : 16;
    while (cap < need) cap *= 2;
    uint32_t *n = realloc(l->c, (size_t)cap * 4);
    if (!n) return false;
    l->c = n;
    l->cap = cap;
    return true;
}

static bool lines_insert(int at) {
    if (nlines == lcap) {
        int cap = lcap ? lcap * 2 : 64;
        struct line *n = realloc(L, (size_t)cap * sizeof *n);
        if (!n) return false;
        L = n;
        lcap = cap;
    }
    memmove(&L[at + 1], &L[at], (size_t)(nlines - at) * sizeof *L);
    L[at] = (struct line){ 0 };
    nlines++;
    return true;
}

static void lines_remove(int at) {
    free(L[at].c);
    memmove(&L[at], &L[at + 1], (size_t)(nlines - at - 1) * sizeof *L);
    nlines--;
}

static void set_msg(const char *m) { snprintf(msg, sizeof msg, "%s", m); }

// ---- dosya -------------------------------------------------------------------

static void load(void) {
    nlines = 0;
    lines_insert(0);
    if (!path[0]) return;
    char *buf = malloc(MAX_FILE + 1);
    if (!buf) { set_msg("Bellek yetersiz"); return; }
    long n = file_read(path, buf, MAX_FILE);
    if (n < 0) { free(buf); snprintf(msg, sizeof msg, "Yeni dosya: %s", path); return; }
    buf[n] = 0;
    const char *s = buf, *end = buf + n;
    int cur = 0;
    while (s < end) {
        if (*s == '\n') { lines_insert(++cur); s++; continue; }
        if (*s == '\r') { s++; continue; }
        uint32_t cp = utf8_next(&s);
        int reps = cp == '\t' ? 4 : 1;
        if (cp == '\t') cp = ' ';
        struct line *l = &L[cur];
        if (!line_reserve(l, l->len + reps)) break;
        while (reps--) l->c[l->len++] = cp;
    }
    // Dosya sondaki satır sonuyla bitiyorsa son boş satırı gösterme
    if (nlines > 1 && L[nlines - 1].len == 0 && n > 0 && buf[n - 1] == '\n') lines_remove(nlines - 1);
    free(buf);
    snprintf(msg, sizeof msg, "%s: %d satır", path, nlines);
}

static bool save(void) {
    size_t total = 0;
    for (int i = 0; i < nlines; i++) total += (size_t)L[i].len * 4 + 1;   // UTF-8: en fazla 4 bayt
    char *buf = malloc(total + 1);
    if (!buf) { set_msg("Bellek yetersiz"); return false; }
    size_t p = 0;
    for (int i = 0; i < nlines; i++) {
        for (int k = 0; k < L[i].len; k++) p += (size_t)utf8_put(buf + p, L[i].c[k]);
        buf[p++] = '\n';
    }
    long r = file_write(path, buf, p, false);
    free(buf);
    if (r < 0) { snprintf(msg, sizeof msg, "Kaydedilemedi: %s", path); return false; }
    dirty = false;
    snprintf(msg, sizeof msg, "Kaydedildi: %s (%d satır, %lu bayt)", path, nlines, (unsigned long)p);
    return true;
}

// ---- düzenleme ---------------------------------------------------------------

static void clamp_cursor(void) {
    if (cy < 0) cy = 0;
    if (cy >= nlines) cy = nlines - 1;
    if (cx > L[cy].len) cx = L[cy].len;
    if (cx < 0) cx = 0;
}

static int poscmp(int y1, int x1, int y2, int x2) { return y1 != y2 ? (y1 < y2 ? -1 : 1) : (x1 < x2 ? -1 : x1 > x2); }

// Seçimin baş/son konumu (sıralı); seçim yoksa false
static bool sel_range(int *y1, int *x1, int *y2, int *x2) {
    if (!sel_on || !poscmp(ay, ax, cy, cx)) return false;
    if (poscmp(ay, ax, cy, cx) < 0) { *y1 = ay; *x1 = ax; *y2 = cy; *x2 = cx; }
    else { *y1 = cy; *x1 = cx; *y2 = ay; *x2 = ax; }
    return true;
}

static void sel_clear(void) { sel_on = marking = false; }

// ---- iki temel işlem (geri alma kaydı tutmaz) -------------------------------------

// (y,x)'e n kod noktası ekler ('\n' yeni satır); bitiş konumunu döner
static bool raw_insert(int y, int x, const uint32_t *t, int n, int *ey, int *ex) {
    struct line *l = &L[y];
    int tail_n = l->len - x;
    uint32_t *tail = malloc((size_t)(tail_n + 1) * 4);
    if (!tail) return false;
    memcpy(tail, l->c + x, (size_t)tail_n * 4);
    l->len = x;
    int cur = y;
    for (int i = 0; i < n; i++) {
        if (t[i] == '\n') {
            if (!lines_insert(cur + 1)) break;
            cur++;
            continue;
        }
        struct line *c = &L[cur];
        if (!line_reserve(c, c->len + 1)) break;
        c->c[c->len++] = t[i];
    }
    *ey = cur;
    *ex = L[cur].len;
    struct line *c = &L[cur];
    if (line_reserve(c, c->len + tail_n + 1)) {
        memcpy(c->c + c->len, tail, (size_t)tail_n * 4);
        c->len += tail_n;
    }
    free(tail);
    dirty = true;
    return true;
}

// (y1,x1)-(y2,x2) aralığını siler, silinen metni (malloc) döner
static uint32_t *raw_delete(int y1, int x1, int y2, int x2, int *n) {
    int total = 0;
    for (int y = y1; y <= y2; y++) total += (y == y2 ? x2 : L[y].len) - (y == y1 ? x1 : 0) + (y < y2);
    uint32_t *t = malloc((size_t)(total + 1) * 4);
    if (!t) { *n = 0; return NULL; }
    int k = 0;
    for (int y = y1; y <= y2; y++) {
        int from = y == y1 ? x1 : 0, to = y == y2 ? x2 : L[y].len;
        for (int x = from; x < to; x++) t[k++] = L[y].c[x];
        if (y < y2) t[k++] = '\n';
    }
    *n = k;
    struct line *a = &L[y1], *b = &L[y2];
    int rest = b->len - x2;
    if (y1 == y2) {
        memmove(a->c + x1, a->c + x2, (size_t)rest * 4);
        a->len = x1 + rest;
    } else {
        if (line_reserve(a, x1 + rest + 1)) {
            memcpy(a->c + x1, b->c + x2, (size_t)rest * 4);
            a->len = x1 + rest;
        }
        for (int y = y2; y > y1; y--) lines_remove(y);
    }
    dirty = true;
    return t;
}

// ---- geri alma kayıtlı işlemler ----------------------------------------------------

static void push_op(struct op *st, int *n, struct op o) {
    if (*n == MAX_UNDO) {                       // en eskiyi at
        free(st[0].t);
        memmove(st, st + 1, (MAX_UNDO - 1) * sizeof *st);
        (*n)--;
    }
    st[(*n)++] = o;
}

static void clear_redo(void) {
    for (int i = 0; i < nredo; i++) free(redo_st[i].t);
    nredo = 0;
}

static void new_group(void) { group_id++; typing = false; }

static void do_insert(const uint32_t *t, int n) {
    if (!n) return;
    int ey, ex, y = cy, x = cx;
    uint32_t *copy = malloc((size_t)n * 4);
    if (!copy || !raw_insert(y, x, t, n, &ey, &ex)) { free(copy); return; }
    memcpy(copy, t, (size_t)n * 4);
    struct op *last = nundo ? &undo_st[nundo - 1] : NULL;
    // Yazma birleştirme: aynı gruptaki bir önceki eklemenin hemen sonuna eklenen tek satırlık metin
    if (typing && last && last->ins && last->group == group_id && last->y == y && last->x + last->n == x &&
        n == 1 && t[0] != '\n') {
        uint32_t *grown = realloc(last->t, (size_t)(last->n + 1) * 4);
        if (grown) { grown[last->n++] = t[0]; last->t = grown; free(copy); cy = ey; cx = ex; clear_redo(); return; }
    }
    push_op(undo_st, &nundo, (struct op){ true, y, x, n, copy, group_id, cy, cx });
    clear_redo();
    cy = ey;
    cx = ex;
}

static void do_delete(int y1, int x1, int y2, int x2) {
    if (!poscmp(y1, x1, y2, x2)) return;
    int n;
    int cy0 = cy, cx0 = cx;
    uint32_t *t = raw_delete(y1, x1, y2, x2, &n);
    if (!t) return;
    push_op(undo_st, &nundo, (struct op){ false, y1, x1, n, t, group_id, cy0, cx0 });
    clear_redo();
    cy = y1;
    cx = x1;
}

// Seçim varsa siler (aynı grupta); true: silindi
static bool delete_selection(void) {
    int y1, x1, y2, x2;
    if (!sel_range(&y1, &x1, &y2, &x2)) { sel_clear(); return false; }
    do_delete(y1, x1, y2, x2);
    sel_clear();
    return true;
}

// Eklenen metnin bitiş konumu
static void ins_end(const struct op *o, int *ey, int *ex) {
    int y = o->y, x = o->x;
    for (int i = 0; i < o->n; i++) {
        if (o->t[i] == '\n') { y++; x = 0; } else x++;
    }
    *ey = y;
    *ex = x;
}

// Bir işlemi tersine uygular; ters işlemi döner (yinele/geri al yığınına)
static struct op apply_inverse(struct op o) {
    int ey, ex;
    if (o.ins) {
        ins_end(&o, &ey, &ex);
        int n;
        uint32_t *t = raw_delete(o.y, o.x, ey, ex, &n);
        free(t);
        cy = o.y; cx = o.x;
        o.ins = false;
    } else {
        raw_insert(o.y, o.x, o.t, o.n, &ey, &ex);
        cy = ey; cx = ex;
        o.ins = true;
    }
    return o;
}

static void undo(void) {
    if (!nundo) { set_msg("Geri alınacak bir şey yok"); return; }
    int g = undo_st[nundo - 1].group, cy0 = undo_st[nundo - 1].cy0, cx0 = undo_st[nundo - 1].cx0;
    while (nundo && undo_st[nundo - 1].group == g) {
        struct op o = undo_st[--nundo];
        cy0 = o.cy0; cx0 = o.cx0;
        push_op(redo_st, &nredo, apply_inverse(o));
    }
    cy = cy0; cx = cx0;
    clamp_cursor();
    sel_clear();
    new_group();
    snprintf(msg, sizeof msg, "Geri alındı (%d kaldı)", nundo);
}

static void redo(void) {
    if (!nredo) { set_msg("Yinelenecek bir şey yok"); return; }
    int g = redo_st[nredo - 1].group;
    while (nredo && redo_st[nredo - 1].group == g) {
        struct op o = redo_st[--nredo];
        struct op inv = apply_inverse(o);
        inv.cy0 = o.cy0; inv.cx0 = o.cx0;
        // apply_inverse yığına koymaz; geri al yığınına doğrudan ekle (redo'yu temizlemeden)
        if (nundo == MAX_UNDO) { free(undo_st[0].t); memmove(undo_st, undo_st + 1, (MAX_UNDO - 1) * sizeof *undo_st); nundo--; }
        undo_st[nundo++] = inv;
    }
    clamp_cursor();
    sel_clear();
    new_group();
    set_msg("Yinelendi");
}

// ---- kullanıcı eylemleri --------------------------------------------------------------

static void insert_char(uint32_t cp) {
    if (sel_on) { new_group(); delete_selection(); typing = true; }   // silme + yazılanlar tek adımda geri alınır
    if (!typing) { new_group(); typing = true; }
    do_insert(&cp, 1);
}

static void newline(void) {
    new_group();
    delete_selection();
    struct line *cur = &L[cy];
    uint32_t t[1 + 64];
    int n = 0;
    t[n++] = '\n';
    while (n - 1 < cur->len && n - 1 < 64 && cur->c[n - 1] == ' ' && n - 1 < cx) { t[n] = ' '; n++; }   // girinti korunur
    do_insert(t, n);
}

static void backspace(void) {
    new_group();
    if (delete_selection()) return;
    if (cx > 0) do_delete(cy, cx - 1, cy, cx);
    else if (cy > 0) do_delete(cy - 1, L[cy - 1].len, cy, 0);
}

static void delete_char(void) {
    new_group();
    if (delete_selection()) return;
    if (cx < L[cy].len) do_delete(cy, cx, cy, cx + 1);
    else if (cy + 1 < nlines) do_delete(cy, cx, cy + 1, 0);
}

static void set_clip(const uint32_t *t, int n) {
    free(clip);
    clip = malloc((size_t)(n + 1) * 4);
    clip_len = clip ? n : 0;
    if (clip) memcpy(clip, t, (size_t)n * 4);
    clip_have = clip != NULL;
    // Sistem panosuna UTF-8 olarak (Börü, kabuk ve tut da görür)
    char *u = malloc((size_t)n * 4 + 1);
    if (u) {
        size_t k = 0;
        for (int i = 0; i < n; i++) k += (size_t)utf8_put(u + k, t[i]);
        clip_set(u, k);
        free(u);
    }
}

static void copy_selection(bool cut) {
    int y1, x1, y2, x2;
    if (!sel_range(&y1, &x1, &y2, &x2)) {
        if (!cut) { set_msg("Seçim yok (Ctrl+A tümü, Ctrl+B ya da fareyle seç)"); return; }
        // Seçim yok: tüm satırı kes. Panoya "satır\n" girer; yapıştırınca imlecin satırının önüne.
        // Son satır silinmez, boşaltılır (imleç yerinde kalsın).
        new_group();
        int y = cy;
        bool last_line = y + 1 >= nlines;
        int ln = L[y].len;
        uint32_t *c = malloc((size_t)(ln + 2) * 4);
        if (!c) return;
        memcpy(c, L[y].c, (size_t)ln * 4);
        c[ln] = '\n';
        set_clip(c, ln + 1);
        free(c);
        if (last_line) do_delete(y, 0, y, ln);
        else do_delete(y, 0, y + 1, 0);
        cx = 0;
        line_paste_pending = true;
        set_msg("Satır kesildi (Ctrl+V yapıştırır)");
        return;
    }
    int n = 0;
    for (int y = y1; y <= y2; y++) n += (y == y2 ? x2 : L[y].len) - (y == y1 ? x1 : 0) + (y < y2);
    uint32_t *t = malloc((size_t)(n + 1) * 4);
    if (!t) return;
    int k = 0;
    for (int y = y1; y <= y2; y++) {
        for (int x = y == y1 ? x1 : 0; x < (y == y2 ? x2 : L[y].len); x++) t[k++] = L[y].c[x];
        if (y < y2) t[k++] = '\n';
    }
    set_clip(t, k);
    free(t);
    line_paste_pending = false;
    if (cut) { new_group(); delete_selection(); snprintf(msg, sizeof msg, "Kesildi (%d karakter)", k); }
    else snprintf(msg, sizeof msg, "Kopyalandı (%d karakter)", k);
}

static void paste(void) {
    // Sistem panosu başka bir programdan değiştiyse onu yapıştır
    size_t sl;
    char *sys = clip_get(&sl);
    if (sys) {
        uint32_t *t = malloc((sl + 1) * 4);
        int n = 0;
        if (t) for (const char *p = sys; *p; ) { uint32_t c = utf8_next(&p); if (c != '\r') t[n++] = c; }
        bool same = t && clip_have && n == clip_len && !memcmp(t, clip, (size_t)n * 4);
        if (t && !same) { free(clip); clip = t; clip_len = n; clip_have = true; line_paste_pending = false; t = NULL; }
        free(t);
        free(sys);
    }
    if (!clip_have) { set_msg("Pano boş"); return; }
    new_group();
    delete_selection();
    if (line_paste_pending) cx = 0;      // kesilen tam satır: imlecin satırının önüne
    do_insert(clip, clip_len);
}

static void select_all(void) {
    ay = 0; ax = 0;
    cy = nlines - 1; cx = L[cy].len;
    sel_on = true;
    marking = false;
    set_msg("Tümü seçildi");
}

// Bir UTF-8 metnini kod noktalarına çevirir
static int decode(const char *s, uint32_t *out, int max) {
    int n = 0;
    while (*s && n < max) out[n++] = utf8_next(&s);
    return n;
}

static bool find_next(const char *q, bool from_next) {
    uint32_t needle[96];
    int nl = decode(q, needle, 96);
    if (!nl) return false;
    for (int pass = 0; pass <= nlines; pass++) {
        int y = (cy + pass) % nlines;
        int start = pass == 0 ? cx + (from_next ? 1 : 0) : 0;
        struct line *l = &L[y];
        for (int x = start; x + nl <= l->len; x++) {
            int k = 0;
            while (k < nl && l->c[x + k] == needle[k]) k++;
            if (k == nl) { cy = y; cx = x; return true; }
        }
    }
    return false;
}

// İmleci görünür tut
static void scroll(void) {
    if (cy < top) top = cy;
    if (cy >= top + ROWS) top = cy - ROWS + 1;
    if (cx < left) left = cx;
    if (cx >= left + COLS) left = cx - COLS + 1;
}

// ---- çizim -------------------------------------------------------------------

static void draw(void) {
    cv_fill(&cv, 0, 0, W, H, C_BG);
    cv_fill(&cv, 0, 0, GUTTER - 4, H - STATUS_H, C_GUTTER);
    uint32_t needle[96];
    int nl = searching ? decode(last_find, needle, 96) : 0;
    int sy1, sx1, sy2, sx2;
    bool sel = sel_range(&sy1, &sx1, &sy2, &sx2);
    for (int r = 0; r < ROWS; r++) {
        int y = top + r;
        if (y >= nlines) break;
        int py = 2 + r * CH;
        if (y == cy) cv_fill(&cv, GUTTER - 4, py, W - GUTTER + 4, CH, C_CURLINE);
        char num[12];
        snprintf(num, sizeof num, "%5d", y + 1);
        cv_text(&cv, 0, py, num, y == cy ? C_TEXT : C_LINENO, 1);
        struct line *l = &L[y];
        if (sel && y >= sy1 && y <= sy2) {                  // seçim vurgusu (satır sonu da seçiliyse bir hücre fazla)
            int from = y == sy1 ? sx1 : 0, to = y == sy2 ? sx2 : l->len + 1;
            if (from < left) from = left;
            if (to > left + COLS) to = left + COLS;
            if (to > from) cv_fill(&cv, GUTTER + (from - left) * CW, py, (to - from) * CW, CH, C_SEL);
        }
        for (int c = 0; c < COLS; c++) {
            int x = left + c;
            if (x >= l->len) break;
            int px = GUTTER + c * CW;
            if (nl) {                                   // aranan kelimeyi vurgula
                for (int s = x - nl + 1; s <= x; s++) {
                    if (s < 0 || s + nl > l->len) continue;
                    int k = 0;
                    while (k < nl && l->c[s + k] == needle[k]) k++;
                    if (k == nl) { cv_fill(&cv, px, py, CW, CH, C_FOUND); break; }
                }
            }
            cv_glyph(&cv, px, py, l->c[x], C_TEXT);
        }
    }
    // İmleç
    if (mode == M_EDIT) {
        int px = GUTTER + (cx - left) * CW, py = 2 + (cy - top) * CH;
        cv_fill(&cv, px, py, 2, CH, C_CURSOR);
    }
    // Durum çubuğu
    cv_fill(&cv, 0, H - STATUS_H, W, STATUS_H, C_STATUS);
    char st[200];
    if (mode != M_EDIT) {
        const char *p = mode == M_SAVE_AS ? "Kaydet (dosya adı): " : mode == M_FIND ? "Ara: " : "Satıra git: ";
        snprintf(st, sizeof st, "%s%s_", p, input);
        cv_text(&cv, 6, H - STATUS_H + 2, st, C_CURSOR, 1);
    } else {
        snprintf(st, sizeof st, "%s%s", path[0] ? path : "(adsız)", dirty ? " *" : "");
        cv_text(&cv, 6, H - STATUS_H + 2, st, C_TEXT, 1);
        if (sel) snprintf(st, sizeof st, "seçim %d satır  %d:%d", sy2 - sy1 + 1, cy + 1, cx + 1);
        else snprintf(st, sizeof st, "%d:%d", cy + 1, cx + 1);
        cv_text(&cv, W - 6 - cv_text_width(st, 1), H - STATUS_H + 2, st, C_DIM, 1);
        int x = 6 + cv_text_width(path[0] ? path : "(adsız)", 1) + 40;
        cv_text(&cv, x, H - STATUS_H + 2, msg, C_DIM, 1);
    }
    win_draw(win, cv.px, W, H);
}

// ---- girişler ----------------------------------------------------------------

static bool finish_input(void) {
    enum mode m = mode;
    mode = M_EDIT;
    if (!input_len) return true;
    if (m == M_SAVE_AS) {
        if (input[0] == '/') snprintf(path, sizeof path, "%s", input);
        else {
            char cwd[96];
            if (getcwd(cwd, sizeof cwd) < 0) snprintf(cwd, sizeof cwd, "/");
            snprintf(path, sizeof path, "%s%s%s", cwd, cwd[strlen(cwd) - 1] == '/' ? "" : "/", input);
        }
        save();
    } else if (m == M_FIND) {
        snprintf(last_find, sizeof last_find, "%s", input);
        searching = find_next(last_find, false);
        if (!searching) snprintf(msg, sizeof msg, "Bulunamadı: %s", last_find);
        else set_msg("Enter / Ctrl+F: sonraki, başka tuş: aramayı bitir");
    } else if (m == M_GOTO) {
        cy = atoi(input) - 1;
        cx = 0;
        clamp_cursor();
    }
    return true;
}

static void input_key(uint32_t k) {
    if (k == 27) { mode = M_EDIT; set_msg("Vazgeçildi"); return; }
    if (k == '\n') { finish_input(); return; }
    if (k == '\b') {                                     // UTF-8: son karakterin tüm baytlarını sil
        while (input_len > 0 && (input[input_len - 1] & 0xC0) == 0x80) input_len--;
        if (input_len > 0) input_len--;
        input[input_len] = 0;
        return;
    }
    if (k < 32 || k >= 0xE000) return;
    if (input_len + 4 >= (int)sizeof input) return;
    input_len += utf8_put(input + input_len, k);
    input[input_len] = 0;
}

static void start_input(enum mode m, const char *initial) {
    mode = m;
    snprintf(input, sizeof input, "%s", initial ? initial : "");
    input_len = (int)strlen(input);
}

// false: çık
static bool is_move(uint32_t k) {
    return k == TUS_SOL || k == TUS_SAG || k == TUS_YUKARI || k == TUS_ASAGI || k == TUS_BAS || k == TUS_SON ||
           k == TUS_SAYFA_YUKARI || k == TUS_SAYFA_ASAGI;
}

static bool key(uint32_t k) {
    if (mode != M_EDIT) { input_key(k); return true; }
    bool was_quit = quit_armed;
    quit_armed = false;
    if (is_move(k)) {
        typing = false;
        if (!marking) sel_clear();
    }
    switch (k) {
    case 27:                                             // Esc: önce seçimi/işareti kaldır
        if (sel_on || marking) { sel_clear(); set_msg("Seçim kaldırıldı"); return true; }
        /* fallthrough */
    case 17:                                             // Ctrl+Q
        if (dirty && !was_quit) {
            quit_armed = true;
            set_msg("Kaydedilmemiş değişiklik var! Çıkmak için tekrar bas, kaydetmek için Ctrl+S");
            return true;
        }
        return false;
    case 19:                                             // Ctrl+S
        if (path[0]) save();
        else start_input(M_SAVE_AS, NULL);
        return true;
    case 6:                                              // Ctrl+F
        if (searching) {                                 // arama sürüyor: sonraki
            if (!find_next(last_find, true)) set_msg("Başka yok");
        } else {
            start_input(M_FIND, last_find);
        }
        return true;
    case 7: start_input(M_GOTO, NULL); return true;      // Ctrl+G
    case 26: undo(); return true;                        // Ctrl+Z
    case 25: redo(); return true;                        // Ctrl+Y
    case 1: select_all(); return true;                   // Ctrl+A
    case 2:                                              // Ctrl+B: seçimi başlat
        ay = cy; ax = cx; sel_on = true; marking = true;
        set_msg("Seçim başladı: oklarla genişlet, Ctrl+C/X ile al, Esc bırak");
        return true;
    case 3: copy_selection(false); marking = false; return true;          // Ctrl+C
    case 24: case 11: copy_selection(true); clamp_cursor(); return true;  // Ctrl+X, Ctrl+K
    case 22: case 21: paste(); clamp_cursor(); return true;               // Ctrl+V, Ctrl+U
    case '\n':
        if (searching) {                                 // arama sonrası Enter: sonraki
            if (!find_next(last_find, true)) set_msg("Başka yok");
            return true;
        }
        newline();
        break;
    case '\b': backspace(); break;
    case '\t': {
        static const uint32_t sp[4] = { ' ', ' ', ' ', ' ' };
        new_group();
        delete_selection();
        do_insert(sp, 4);
        break;
    }
    case TUS_SIL: delete_char(); break;
    case TUS_SOL:
        if (cx > 0) cx--;
        else if (cy > 0) { cy--; cx = L[cy].len; }
        break;
    case TUS_SAG:
        if (cx < L[cy].len) cx++;
        else if (cy + 1 < nlines) { cy++; cx = 0; }
        break;
    case TUS_YUKARI: cy--; break;
    case TUS_ASAGI: cy++; break;
    case TUS_BAS: cx = 0; break;
    case TUS_SON: cx = L[cy].len; break;
    case TUS_SAYFA_YUKARI: cy -= ROWS - 1; break;
    case TUS_SAYFA_ASAGI: cy += ROWS - 1; break;
    default:
        if (k >= 32 && k < 0xE000) insert_char(k);
        break;
    }
    if (searching) { searching = false; msg[0] = 0; }   // başka bir tuş aramayı bitirir
    clamp_cursor();
    return true;
}

int main(int argc, char **argv) {
    if (argc > 1) {
        if (argv[1][0] == '/') snprintf(path, sizeof path, "%s", argv[1]);
        else {
            char cwd[96];
            if (getcwd(cwd, sizeof cwd) < 0) snprintf(cwd, sizeof cwd, "/");
            snprintf(path, sizeof path, "%s%s%s", cwd, cwd[strlen(cwd) - 1] == '/' ? "" : "/", argv[1]);
        }
    }
    char title[160];
    snprintf(title, sizeof title, "Düzenle%s%s", path[0] ? " - " : "", path);
    win = win_create(W, H, title);
    if (win < 0 || !cv_init(&cv, W, H)) { printf("Pencere açılamadı\n"); return 1; }
    load();
    if (!msg[0]) set_msg("Ctrl+S kaydet, Ctrl+Z geri al, Ctrl+F ara, Ctrl+Q çık");
    bool redraw = true;
    for (;;) {
        if (redraw) { scroll(); draw(); redraw = false; }
        struct win_event ev;
        if (!win_event(win, &ev, 1000)) continue;
        switch (ev.type) {
        case EV_CLOSE:
            if (dirty && !quit_armed) {
                quit_armed = true;
                set_msg("Kaydedilmemiş değişiklik var! Kapatmak için tekrar kapat");
                break;
            }
            return 0;
        case EV_KEY:
            if (!key((uint32_t)ev.a)) return 0;
            break;
        case EV_DOWN:
        case EV_MOVE:
            if (mode != M_EDIT || (ev.type == EV_MOVE && !mouse_drag)) continue;
            if (ev.type == EV_DOWN && ev.b >= H - STATUS_H) continue;
            {
                int y = ev.b < 2 ? -1 : (ev.b - 2) / CH;    // sürüklerken pencere dışına: kaydır
                cy = top + y;
                cx = left + (ev.a - GUTTER + CW / 2) / CW;
                clamp_cursor();
            }
            typing = false;
            if (ev.type == EV_DOWN) { mouse_drag = true; marking = false; ay = cy; ax = cx; sel_on = false; }
            else sel_on = poscmp(ay, ax, cy, cx) != 0;
            break;
        case EV_UP:
            mouse_drag = false;
            continue;
        case EV_WHEEL: {                                     // tekerlek: görünümü 3 satır kaydır, imleç içinde kalsın
            int max = nlines - ROWS > 0 ? nlines - ROWS : 0;
            top += ev.c * 3;
            if (top > max) top = max;
            if (top < 0) top = 0;
            if (cy < top) cy = top;
            if (cy >= top + ROWS) cy = top + ROWS - 1;
            clamp_cursor();
            break;
        }
        default:
            continue;
        }
        redraw = true;
    }
}
