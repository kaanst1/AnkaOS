// Düzenle: pencereli metin düzenleyici.
//   duzenle [dosya]
// Tuşlar: oklar, Home/End, PgUp/PgDn, Delete, Tab (4 boşluk)
//   Ctrl+S kaydet   Ctrl+F ara (Enter: sonraki)   Ctrl+G satıra git
//   Ctrl+K satırı kes   Ctrl+U yapıştır   Ctrl+Q / Esc çık (kaydedilmemişse iki kez)
// Fareyle tıklayınca imleç oraya gider. Metin UTF-8 olarak okunur/yazılır (Türkçe karakterler dahil).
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

// Kes/yapıştır tamponu (tek satır)
static uint32_t *clip;
static int clip_len;
static bool clip_set;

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
    for (int i = 0; i < nlines; i++) total += (size_t)L[i].len * 3 + 1;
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

static void insert_char(uint32_t cp) {
    struct line *l = &L[cy];
    if (!line_reserve(l, l->len + 1)) return;
    memmove(&l->c[cx + 1], &l->c[cx], (size_t)(l->len - cx) * 4);
    l->c[cx++] = cp;
    l->len++;
    dirty = true;
}

static void newline(void) {
    if (!lines_insert(cy + 1)) return;
    struct line *cur = &L[cy], *nx = &L[cy + 1];
    // Girinti korunur
    int indent = 0;
    while (indent < cur->len && cur->c[indent] == ' ' && indent < cx) indent++;
    int rest = cur->len - cx;
    if (!line_reserve(nx, rest + indent + 1)) return;
    for (int i = 0; i < indent; i++) nx->c[i] = ' ';
    memcpy(nx->c + indent, cur->c + cx, (size_t)rest * 4);
    nx->len = indent + rest;
    cur->len = cx;
    cy++;
    cx = indent;
    dirty = true;
}

static void backspace(void) {
    if (cx > 0) {
        struct line *l = &L[cy];
        memmove(&l->c[cx - 1], &l->c[cx], (size_t)(l->len - cx) * 4);
        l->len--;
        cx--;
    } else if (cy > 0) {
        struct line *prev = &L[cy - 1], *cur = &L[cy];
        if (!line_reserve(prev, prev->len + cur->len + 1)) return;
        cx = prev->len;
        memcpy(prev->c + prev->len, cur->c, (size_t)cur->len * 4);
        prev->len += cur->len;
        lines_remove(cy);
        cy--;
    } else {
        return;
    }
    dirty = true;
}

static void delete_char(void) {
    if (cx < L[cy].len) { cx++; backspace(); }
    else if (cy + 1 < nlines) { cy++; cx = 0; backspace(); }
}

static void cut_line(void) {
    struct line *l = &L[cy];
    free(clip);
    clip = malloc((size_t)(l->len + 1) * 4);
    clip_len = l->len;
    if (clip) memcpy(clip, l->c, (size_t)l->len * 4);
    clip_set = clip != NULL;
    if (nlines > 1 && cy < nlines - 1) lines_remove(cy);
    else l->len = 0;                                     // son satır: boşalt (imleç yerinde kalsın)
    cx = 0;
    clamp_cursor();
    dirty = true;
    set_msg("Satır kesildi (Ctrl+U yapıştırır)");
}

static void paste_line(void) {
    if (!clip_set || !lines_insert(cy)) return;
    struct line *l = &L[cy];
    if (!line_reserve(l, clip_len + 1)) return;
    memcpy(l->c, clip, (size_t)clip_len * 4);
    l->len = clip_len;
    cy++;
    cx = 0;
    dirty = true;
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
    for (int r = 0; r < ROWS; r++) {
        int y = top + r;
        if (y >= nlines) break;
        int py = 2 + r * CH;
        if (y == cy) cv_fill(&cv, GUTTER - 4, py, W - GUTTER + 4, CH, C_CURLINE);
        char num[12];
        snprintf(num, sizeof num, "%5d", y + 1);
        cv_text(&cv, 0, py, num, y == cy ? C_TEXT : C_LINENO, 1);
        struct line *l = &L[y];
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
        snprintf(st, sizeof st, "%d:%d", cy + 1, cx + 1);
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
static bool key(uint32_t k) {
    if (mode != M_EDIT) { input_key(k); return true; }
    bool was_quit = quit_armed;
    quit_armed = false;
    switch (k) {
    case 17: case 27:                                    // Ctrl+Q, Esc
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
    case 11: cut_line(); return true;                    // Ctrl+K
    case 21: paste_line(); return true;                  // Ctrl+U
    case '\n':
        if (searching) {                                 // arama sonrası Enter: sonraki
            if (!find_next(last_find, true)) set_msg("Başka yok");
            return true;
        }
        newline();
        break;
    case '\b': backspace(); break;
    case '\t': for (int i = 0; i < 4; i++) insert_char(' '); break;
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
    if (!msg[0]) set_msg("Ctrl+S kaydet, Ctrl+F ara, Ctrl+Q çık");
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
            if (ev.b < H - STATUS_H && mode == M_EDIT) {
                cy = top + (ev.b - 2) / CH;
                cx = left + (ev.a - GUTTER + CW / 2) / CW;
                clamp_cursor();
            }
            break;
        default:
            continue;
        }
        redraw = true;
    }
}
