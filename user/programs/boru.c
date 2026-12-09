// boru: Börü, AnkaOS'un web tarayıcısı. Sekmeler, adres çubuğu, geri/ileri/yenile; HTML'i (betik
// ve stil olmadan) metin, başlık, liste, bağlantı, tablo satırı gibi bloklarla dizer.
//   boru [adres]        pencerede açar
//   boru -m adres       sayfayı metin olarak yazar (pencere açmaz; testler ve terminal için)
// Adres çubuğu: "https://...", "http://...", "/yol/dosya.html" (yerel dosya), "boru:yeni",
// "boru:yardim"; nokta içeren tek kelime https:// ile açılır, diğerleri Vikipedi'de aranır.
// Tuşlar: Ctrl+L adres, Ctrl+F sayfada bul, Ctrl+T yeni sekme, Ctrl+W sekmeyi kapat, Ctrl+R yenile, Ctrl+Tab sonraki sekme, Tab form kutuları,
// Backspace geri, oklar/PgUp/PgDn/boşluk/Home/End kaydırır.
#include "anka.h"
#include "font.h"      // font_glyph (eğik yazı için glif bitleri)

#define W 1040
#define H 720
#define TAB_H 36
#define BAR_H 44
#define TOP (TAB_H + BAR_H)
#define STATUS_H 22
#define SB_W 12
#define MARGIN 24
#define LINE 18                     // satır yüksekliği (ölçek 1)
#define MAX_TABS 8
#define HIST_MAX 32
#define URL_MAX 512
#define PAGE_W (W - SB_W)
#define VIEW_H (H - TOP)

// Renkler (Chrome açık temasına yakın)
#define C_STRIP   0xDEE1E6
#define C_TAB     0xFFFFFF
#define C_TAB_IN  0xC8CCD2
#define C_BAR     0xFFFFFF
#define C_OMNI    0xF1F3F4
#define C_OMNI_ON 0xFFFFFF
#define C_FOCUS   0x1A73E8
#define C_ICON    0x5F6368
#define C_ICON_OFF 0xBDC1C6
#define C_TEXT    0x202124
#define C_DIM     0x5F6368
#define C_LINK    0x1A0DAB
#define C_PAGE    0xFFFFFF
#define C_RULE    0xDADCE0
#define C_CODE_BG 0xF1F3F4
#define C_QUOTE   0xC5CAD0
#define C_HEAD    0x202124
#define C_SECURE  0x188038
#define C_LOGO    0xF48C06

// ---- yardımcılar -------------------------------------------------------------------

static bool starts(const char *s, const char *p) { return !strncmp(s, p, strlen(p)); }

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static bool istarts(const char *s, const char *p) {
    for (; *p; s++, p++) if (lower(*s) != *p) return false;
    return true;
}

static void copy(char *d, const char *s, size_t n) {
    size_t i = 0;
    for (; s[i] && i + 1 < n; i++) d[i] = s[i];
    d[i] = 0;
}

// UTF-8 karakter sayısı (n bayt içinde)
static int chars(const char *s, size_t n) {
    int c = 0;
    for (size_t i = 0; i < n; i++) if (((unsigned char)s[i] & 0xC0) != 0x80) c++;
    return c;
}

// ---- belge: dizilmiş sayfa -------------------------------------------------------------
enum { F_BOLD = 1, F_ULINE = 2, F_CODE = 4, F_ITALIC = 8, F_STRIKE = 16 };

struct run { int x, y, w, scale; uint32_t color; uint8_t flags; int link; size_t off, len; int field; int img, h; };
// Resimler: adrese göre bir kez yüklenir; px = çizileceği boyuta (sw x sh) ölçeklenmiş, beyaza karıştırılmış
enum { IMG_WAIT, IMG_DONE, IMG_FAIL };
struct image_ent { char url[URL_MAX]; int state; int ow, oh; uint32_t *orig; int sw, sh; uint32_t *px; bool alt_sized; };
// Form alanları: yazı kutusu (metni sayfa çizilirken alandan alınır), gizli alan, gönder düğmesi
enum { FLD_TEXT, FLD_HIDDEN, FLD_SUBMIT };
struct form { char action[URL_MAX]; bool post; };
struct field { int form, type; char name[64]; char value[256]; char hint[64]; };
struct anchor { char id[64]; int y; };
struct rect { int x, y, w, h; uint32_t color; };

struct doc {
    char *pool; size_t plen, pcap;      // metinler (UTF-8)
    struct run *runs; int nruns, cruns;
    struct rect *rects; int nrects, crects;
    char **links; int nlinks, clinks;
    struct form *forms; int nforms, cforms;
    struct field *fields; int nfields, cfields;
    struct anchor *anchors; int nanchors, canchors;
    struct image_ent *imgs; int nimgs, cimgs;
    char *src; size_t srclen; bool plain;   // yeniden dizmek için (boyutsuz resim yüklenince)
    char base[URL_MAX];
    int height;
    char title[128];
};

static void doc_free(struct doc *d) {
    free(d->pool); free(d->runs); free(d->rects);
    for (int i = 0; i < d->nlinks; i++) free(d->links[i]);
    free(d->links); free(d->forms); free(d->fields); free(d->anchors);
    for (int i = 0; i < d->nimgs; i++) { free(d->imgs[i].orig); free(d->imgs[i].px); }
    free(d->imgs); free(d->src);
    memset(d, 0, sizeof *d);
}

static void *grow(void *p, int *cap, int need, size_t elem) {
    if (need <= *cap) return p;
    int nc = *cap ? *cap * 2 : 64;
    while (nc < need) nc *= 2;
    void *np = realloc(p, (size_t)nc * elem);
    if (!np) return NULL;
    *cap = nc;
    return np;
}

static size_t pool_add(struct doc *d, const char *s, size_t n) {
    if (d->plen + n + 1 > d->pcap) {
        size_t nc = d->pcap ? d->pcap * 2 : 4096;
        while (nc < d->plen + n + 1) nc *= 2;
        char *np = realloc(d->pool, nc);
        if (!np) return d->plen;
        d->pool = np;
        d->pcap = nc;
    }
    memcpy(d->pool + d->plen, s, n);
    size_t off = d->plen;
    d->plen += n;
    d->pool[d->plen] = 0;
    return off;
}

static void add_rect(struct doc *d, int x, int y, int w, int h, uint32_t color) {
    struct rect *r = grow(d->rects, &d->crects, d->nrects + 1, sizeof *r);
    if (!r) return;
    d->rects = r;
    d->rects[d->nrects++] = (struct rect){ x, y, w, h, color };
}

static int add_link(struct doc *d, const char *url) {
    char **l = grow(d->links, &d->clinks, d->nlinks + 1, sizeof *l);
    if (!l) return -1;
    d->links = l;
    char *c = malloc(strlen(url) + 1);
    if (!c) return -1;
    strcpy(c, url);
    d->links[d->nlinks] = c;
    return d->nlinks++;
}

// ---- adresler ---------------------------------------------------------------------------

// base'e göre göreli adresi çözer: "//alan/..", "/yol", "?sorgu", "göreli/yol", "../"
static void resolve(const char *base, const char *ref, char *out, size_t n) {
    while (*ref == ' ' || *ref == '\t' || *ref == '\n') ref++;
    if (starts(ref, "http://") || starts(ref, "https://") || starts(ref, "boru:") || starts(ref, "mailto:")
        || starts(ref, "javascript:")) { copy(out, ref, n); return; }
    if (!*base) { copy(out, ref, n); return; }
    char scheme[16] = "", host[256] = "", path[URL_MAX] = "/";
    const char *p = base;
    if (starts(p, "http://") || starts(p, "https://")) {
        const char *c = strstr(p, "://");
        copy(scheme, p, (size_t)(c - p) + 4 < sizeof scheme ? (size_t)(c - p) + 4 : sizeof scheme);  // "https://"
        p = c + 3;
        size_t hl = 0;
        while (*p && *p != '/' && *p != '?' && *p != '#' && hl < sizeof host - 1) host[hl++] = *p++;
        host[hl] = 0;
    }
    if (*p) copy(path, p, sizeof path);
    char *h = strchr(path, '#'); if (h) *h = 0;
    if (starts(ref, "//")) { snprintf(out, n, "%s%s", scheme[0] ? (starts(scheme, "https") ? "https:" : "http:") : "https:", ref); return; }
    if (*ref == '#') { snprintf(out, n, "%s%s%s%s", scheme, host, path, ref); return; }
    if (*ref == '?') {
        char *q = strchr(path, '?'); if (q) *q = 0;
        snprintf(out, n, "%s%s%s%s", scheme, host, path, ref);
        return;
    }
    char joined[URL_MAX * 2];
    if (*ref == '/') copy(joined, ref, sizeof joined);
    else {
        char *q = strchr(path, '?'); if (q) *q = 0;
        char *slash = path;
        for (char *s = path; *s; s++) if (*s == '/') slash = s;
        slash[1] = 0;                                         // dizin kısmı
        snprintf(joined, sizeof joined, "%s%s", path, ref);
    }
    // "." ve ".." bölümlerini sadeleştir (sorgudan önce)
    char *query = strchr(joined, '?');
    char qs[URL_MAX] = "";
    if (query) { copy(qs, query, sizeof qs); *query = 0; }
    char *segs[64]; int ns = 0;
    char tmp[URL_MAX * 2];
    copy(tmp, joined, sizeof tmp);
    bool trailing = tmp[0] && tmp[strlen(tmp) - 1] == '/';
    for (char *s = tmp; *s; ) {
        while (*s == '/') s++;
        if (!*s) break;
        char *e = s;
        while (*e && *e != '/') e++;
        char save = *e; *e = 0;
        if (!strcmp(s, "..")) { if (ns) ns--; }
        else if (strcmp(s, ".") && ns < 64) segs[ns++] = s;
        if (!save) { if (!strcmp(s, ".") || !strcmp(s, "..")) trailing = true; break; }
        s = e + 1;
    }
    char clean[URL_MAX * 2] = "";
    size_t cl = 0;
    for (int i = 0; i < ns; i++) cl += (size_t)snprintf(clean + cl, sizeof clean - cl, "/%s", segs[i]);
    if (!ns || trailing) snprintf(clean + cl, sizeof clean - cl, "/");
    snprintf(out, n, "%s%s%s%s", scheme, host, clean, qs);
}

static const char *url_host(const char *u, char *out, size_t n) {
    const char *p = strstr(u, "://");
    if (!p) { copy(out, u, n); return out; }
    p += 3;
    size_t i = 0;
    while (*p && *p != '/' && *p != ':' && *p != '?' && i + 1 < n) out[i++] = *p++;
    out[i] = 0;
    return out;
}

// İstek için: boşluk ve ASCII dışı baytlar %XX, parça (#...) atılır
static void url_for_request(const char *u, char *out, size_t n) {
    static const char hx[] = "0123456789ABCDEF";
    size_t o = 0;
    for (; *u && *u != '#' && o + 4 < n; u++) {
        unsigned char c = (unsigned char)*u;
        if (c <= ' ' || c >= 0x80) { out[o++] = '%'; out[o++] = hx[c >> 4]; out[o++] = hx[c & 15]; }
        else out[o++] = (char)c;
    }
    out[o] = 0;
}

// Adres çubuğundaki yazıyı adrese çevirir
static void omnibox_to_url(const char *in, char *out, size_t n) {
    while (*in == ' ') in++;
    if (starts(in, "http://") || starts(in, "https://") || starts(in, "boru:") || in[0] == '/') { copy(out, in, n); return; }
    bool space = strchr(in, ' ') != NULL, dot = strchr(in, '.') != NULL;
    if (!space && (dot || starts(in, "localhost"))) { snprintf(out, n, "https://%s", in); return; }
    // Arama: Vikipedi (arama motorları programla yapılan aramaları engelliyor)
    size_t o = (size_t)snprintf(out, n, "https://tr.wikipedia.org/w/index.php?search=");
    static const char hx[] = "0123456789ABCDEF";
    for (; *in && o + 4 < n; in++) {
        unsigned char c = (unsigned char)*in;
        if (c == ' ') out[o++] = '+';
        else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_')
            out[o++] = (char)c;
        else { out[o++] = '%'; out[o++] = hx[c >> 4]; out[o++] = hx[c & 15]; }
    }
    out[o] = 0;
}

// ---- karakterler ---------------------------------------------------------------------------
// Yazı tipinde ASCII ve Türkçe harfler var: diğerleri en yakın karşılığa çevrilir.

static const char *translit(uint32_t cp) {
    switch (cp) {
    case 0xA0: return " ";
    case 0x2018: case 0x2019: case 0x201A: case 0x2032: case 0xB4: return "'";
    case 0x201C: case 0x201D: case 0x201E: case 0xAB: case 0xBB: case 0x2033: return "\"";
    case 0x2013: case 0x2014: case 0x2212: case 0x2010: case 0x2011: return "-";
    case 0x2026: return "...";
    case 0x2022: case 0xB7: case 0x2027: case 0x25CF: return "*";
    case 0xA9: return "(c)";
    case 0xAE: return "(R)";
    case 0x2122: return "(TM)";
    case 0x20AC: return "EUR";
    case 0x20BA: return "TL";
    case 0xA3: return "GBP";
    case 0xB0: return "o";
    case 0xD7: return "x";
    case 0xF7: return "/";
    case 0x2190: return "<-";
    case 0x2192: return "->";
    case 0x2191: return "^";
    case 0x2193: return "v";
    case 0x203A: case 0x276F: return ">";
    case 0x2039: case 0x276E: return "<";
    case 0xBD: return "1/2";
    case 0xDF: return "ss";
    case 0xC6: return "AE";
    case 0xE6: return "ae";
    case 0x200B: case 0x200C: case 0x200D: case 0xFEFF: case 0xAD: return "";
    }
    // Latin-1 ve Latin Genişletilmiş-A: aksanı at
    static const char l1[] =   // 0xC0-0xFF
        "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPs"
        "aaaaaaaceeeeiiiidnooooo/ouuuuypy";
    if (cp >= 0xC0 && cp <= 0xFF) { static char b[2]; b[0] = l1[cp - 0xC0]; b[1] = 0; return b; }
    static const char la[] =   // 0x100-0x17F
        "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiJjJjKkkLlLlLlLlLlNnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
    if (cp >= 0x100 && cp <= 0x17F) { static char b[2]; b[0] = la[cp - 0x100]; b[1] = 0; return b; }
    return NULL;
}

static bool has_glyph(uint32_t cp) {
    if (cp >= 32 && cp < 127) return true;
    switch (cp) { case 0xE7: case 0xC7: case 0x11F: case 0x11E: case 0x131: case 0x130: case 0xF6: case 0xD6:
                  case 0x15F: case 0x15E: case 0xFC: case 0xDC: return true; }
    return false;
}

// Windows-1254 (Türkçe) 0x80-0xFF -> Unicode
static uint32_t cp1254(uint8_t b) {
    static const uint16_t hi[32] = { 0x20AC, 0, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6, 0x2030, 0x160, 0x2039, 0x152, 0, 0, 0,
                                     0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x2DC, 0x2122, 0x161, 0x203A, 0x153, 0, 0, 0x178 };
    if (b < 0x80) return b;
    if (b < 0xA0) return hi[b - 0x80] ? hi[b - 0x80] : '?';
    switch (b) { case 0xD0: return 0x11E; case 0xDD: return 0x130; case 0xDE: return 0x15E;
                 case 0xF0: return 0x11F; case 0xFD: return 0x131; case 0xFE: return 0x15F; }
    return b;
}

static bool valid_utf8(const char *s, size_t n) {
    for (size_t i = 0; i < n; ) {
        unsigned char c = (unsigned char)s[i];
        int extra = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
        if (extra < 0 || i + (size_t)extra >= n + (extra ? 0 : 1)) return false;
        for (int k = 1; k <= extra; k++) if (((unsigned char)s[i + k] & 0xC0) != 0x80) return false;
        i += (size_t)extra + 1;
    }
    return true;
}

// UTF-8 değilse Windows-1254 sayıp UTF-8'e çevirir (yeni bellek); değilse NULL
static char *to_utf8(const char *s, size_t n, size_t *out_len) {
    if (valid_utf8(s, n)) return NULL;
    char *o = malloc(n * 3 + 1);
    if (!o) return NULL;
    size_t k = 0;
    for (size_t i = 0; i < n; i++) k += (size_t)utf8_put(o + k, cp1254((uint8_t)s[i]));
    o[k] = 0;
    *out_len = k;
    return o;
}

// HTML varlığı (& sonrası) -> kod noktası; used: tüketilen bayt (& dahil), 0: varlık değil
static uint32_t entity(const char *s, size_t *used) {
    static const struct { const char *n; uint32_t cp; } ents[] = {
        { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' }, { "nbsp", 0xA0 },
        { "copy", 0xA9 }, { "reg", 0xAE }, { "trade", 0x2122 }, { "laquo", 0xAB }, { "raquo", 0xBB },
        { "mdash", 0x2014 }, { "ndash", 0x2013 }, { "hellip", 0x2026 }, { "middot", 0xB7 }, { "bull", 0x2022 },
        { "lsquo", 0x2018 }, { "rsquo", 0x2019 }, { "ldquo", 0x201C }, { "rdquo", 0x201D }, { "euro", 0x20AC },
        { "deg", 0xB0 }, { "times", 0xD7 }, { "rarr", 0x2192 }, { "larr", 0x2190 }, { "uarr", 0x2191 },
        { "darr", 0x2193 }, { "shy", 0xAD }, { "ccedil", 0xE7 }, { "Ccedil", 0xC7 }, { "ouml", 0xF6 },
        { "Ouml", 0xD6 }, { "uuml", 0xFC }, { "Uuml", 0xDC }, { "eacute", 0xE9 }, { "zwnj", 0x200C },
    };
    *used = 0;
    if (s[1] == '#') {
        uint32_t v = 0;
        size_t i = 2;
        bool hex = s[2] == 'x' || s[2] == 'X';
        if (hex) i++;
        size_t start = i;
        for (; i < 12; i++) {
            char c = s[i];
            int d = c >= '0' && c <= '9' ? c - '0' : hex && (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
            if (d < 0) break;
            v = v * (hex ? 16 : 10) + (uint32_t)d;
        }
        if (i == start) return 0;
        *used = i + (s[i] == ';');
        return v ? v : '?';
    }
    for (size_t k = 0; k < sizeof ents / sizeof ents[0]; k++) {
        size_t l = strlen(ents[k].n);
        if (!strncmp(s + 1, ents[k].n, l)) { *used = 1 + l + (s[1 + l] == ';'); return ents[k].cp; }
    }
    return 0;
}

// ---- dizgi (layout) -----------------------------------------------------------------------------

#define MAX_DEPTH 16

struct lay {
    struct doc *d;
    int right;                  // satırın sağ sınırı (px)
    int x, y, line_h, indent;
    bool line_start;
    bool space;                 // önceki kelimeden sonra boşluk var
    int gap;                    // sıradaki içerikten önce boşluk (blok aralığı)
    int bold, uline, italic, code, strike, pre, skip, heading;
    int link[MAX_DEPTH], nlink;
    int list_depth; int ol_num[MAX_DEPTH]; bool ol[MAX_DEPTH];
    int quote_y[MAX_DEPTH], nquote;
    int cur;                    // uzatılan run (-1: yok)
    bool in_title, row_first;
    int form, button;           // açık form / düğme alanı (-1: yok)
    int nav;                    // <nav> içi: bloklar tek satırda, '|' ile ayrılır
    bool sep;                   // son eklenen ayırıcıydı
    bool want_bullet;           // <li> açıldı: madde işareti ilk içerikle birlikte çizilir
    char navname[8][16]; int navdepth[8], nnavel;   // açık menü öğeleri (kapanışları sayılır)
    char base[URL_MAX];
    char title[128]; size_t tlen;
};

static int scale_of(struct lay *l) { return l->heading == 1 ? 2 : 1; }

static void newline(struct lay *l) {
    l->y += l->line_h;
    l->x = l->indent;
    l->line_h = LINE * scale_of(l);
    l->line_start = true;
    l->space = false;
    l->cur = -1;
}

static void block(struct lay *l, int gap) {
    if (!l->line_start) newline(l);
    if (gap > l->gap) l->gap = gap;
    l->space = false;
}

static uint32_t cur_color(struct lay *l) {
    if (l->nlink && l->link[l->nlink - 1] >= 0) return C_LINK;
    if (l->heading) return C_HEAD;
    return C_TEXT;
}

static uint8_t cur_flags(struct lay *l) {
    uint8_t f = 0;
    if (l->bold || l->heading) f |= F_BOLD;
    if (l->uline || (l->nlink && l->link[l->nlink - 1] >= 0)) f |= F_ULINE;
    if (l->italic) f |= F_ITALIC;
    if (l->code && !l->pre) f |= F_CODE;
    if (l->strike) f |= F_STRIKE;
    return f;
}

// Satır başına gelinmişse bekleyen blok boşluğunu uygula
static void start_content(struct lay *l) {
    if (l->line_start && l->gap) { l->y += l->gap; l->gap = 0; }
}

// Kelime (UTF-8, çevrilmiş) ekler; önünde boşluk gerekiyorsa ekler, sığmazsa alt satıra geçer
static void bullet(struct lay *l);

static void word(struct lay *l, const char *w, size_t n) {
    if (!n) return;
    if (l->want_bullet) { l->want_bullet = false; bullet(l); }
    int sc = scale_of(l);
    int cw = 8 * sc;
    int ww = chars(w, n) * cw;
    start_content(l);
    bool sp = l->space && !l->line_start;
    if (!l->line_start && l->x + (sp ? cw : 0) + ww > l->right) { newline(l); sp = false; }
    if (l->line_h < LINE * sc) l->line_h = LINE * sc;
    uint32_t color = cur_color(l);
    uint8_t flags = cur_flags(l);
    int link = l->nlink ? l->link[l->nlink - 1] : -1;
    struct doc *d = l->d;
    struct run *r = l->cur >= 0 ? &d->runs[l->cur] : NULL;
    if (r && r->color == color && r->flags == flags && r->link == link && r->field == l->button && r->scale == sc && r->x + r->w == l->x
        && r->off + r->len == d->plen) {
        if (sp) { pool_add(d, " ", 1); r->len++; r->w += cw; l->x += cw; }
        pool_add(d, w, n);
        r->len += n;
        r->w += ww;
        l->x += ww;
    } else {
        if (sp) l->x += cw;
        struct run *nr = grow(d->runs, &d->cruns, d->nruns + 1, sizeof *nr);
        if (!nr) return;
        d->runs = nr;
        size_t off = pool_add(d, w, n);
        d->runs[d->nruns] = (struct run){ l->x, l->y, ww, sc, color, flags, link, off, n, l->button, -1, 0 };
        l->cur = d->nruns++;
        l->x += ww;
    }
    l->line_start = false;
    l->space = false;
    l->sep = false;
}

// Metin parçası: boşlukları birleştirir (pre içinde aynen; satır sonu yeni satır)
static void text(struct lay *l, const char *s, size_t n) {
    if (l->skip) return;
    if (l->in_title) {
        for (size_t i = 0; i < n && l->tlen + 1 < sizeof l->title; i++) {
            char c = s[i] == '\n' || s[i] == '\t' ? ' ' : s[i];
            if (c == ' ' && (!l->tlen || l->title[l->tlen - 1] == ' ')) continue;
            l->title[l->tlen++] = c;
        }
        l->title[l->tlen] = 0;
        return;
    }
    char buf[256];
    size_t bl = 0;
    for (size_t i = 0; i <= n; i++) {
        char c = i < n ? s[i] : ' ';
        bool ws = c == ' ' || c == '\n' || c == '\t' || c == '\r';
        if (l->pre && i < n && (c == '\n' || c == '\t' || c == ' ')) {
            for (size_t k = 0; k < bl; k++) if (buf[k] == 0x02) buf[k] = '?';
            if (bl) { word(l, buf, bl); bl = 0; }
            if (c == '\n') { start_content(l); l->line_start = false; newline(l); }
            else { int k = c == '\t' ? 4 : 1; for (int j = 0; j < k; j++) word(l, " ", 1); }
            continue;
        }
        if (ws) {
            // Yazı tipinin çizemediği harflerden (0x02) oluşan kelime (ör. Arapça dil adı) atlanır
            bool only = bl > 0;
            for (size_t k = 0; k < bl && only; k++) only = buf[k] == 0x02 || strchr("()[]-.,:;'\"", buf[k]);
            for (size_t k = 0; k < bl; k++) if (buf[k] == 0x02) buf[k] = '?';
            if (only && memchr(buf, '?', bl)) bl = 0;
            if (bl) { word(l, buf, bl); bl = 0; }
            if (i < n) l->space = true;
            continue;
        }
        if (bl + 4 >= sizeof buf) { for (size_t k = 0; k < bl; k++) if (buf[k] == 0x02) buf[k] = '?'; word(l, buf, bl); bl = 0; }
        buf[bl++] = c;
    }
}

static void bullet(struct lay *l) {
    start_content(l);
    int d = l->list_depth - 1;
    if (d < 0) return;
    if (l->ol[d]) {
        char num[16];
        int k = snprintf(num, sizeof num, "%d.", ++l->ol_num[d]);
        struct run *nr = grow(l->d->runs, &l->d->cruns, l->d->nruns + 1, sizeof *nr);
        if (!nr) return;
        l->d->runs = nr;
        size_t off = pool_add(l->d, num, (size_t)k);
        l->d->runs[l->d->nruns++] = (struct run){ l->indent - 8 * k - 6, l->y, 8 * k, 1, C_TEXT, 0, -1, off, (size_t)k, -1, -1, 0 };
    } else {
        int s = d == 0 ? 5 : 4;
        if (d == 0) add_rect(l->d, l->indent - 13, l->y + 7, s, s, C_TEXT);
        else { add_rect(l->d, l->indent - 13, l->y + 7, s, 1, C_TEXT); add_rect(l->d, l->indent - 13, l->y + 10, s, 1, C_TEXT);
               add_rect(l->d, l->indent - 13, l->y + 7, 1, 4, C_TEXT); add_rect(l->d, l->indent - 13 + s - 1, l->y + 7, 1, 4, C_TEXT); }
    }
}

static bool tag_is(const char *t, const char *const *list) {
    for (; *list; list++) if (!strcmp(t, *list)) return true;
    return false;
}

static const char *const blocks[] = { "div", "section", "article", "header", "footer", "main", "aside", "form",
    "figure", "figcaption", "address", "center", "fieldset", "details", "summary", "dl", "dt", "table", "caption",
    "tbody", "thead", "tfoot", "noscript", "legend", "menu", NULL };
static const char *const skips[] = { "script", "style", "template", "svg", "select", "iframe", "canvas", "video",
    "audio", "object", "textarea", "math", NULL };

// Öznitelik değeri (ad="değer" / ad='değer' / ad=değer); attrs etiket adından sonrası
static bool attr(const char *attrs, size_t n, const char *name, char *out, size_t on) {
    size_t nl = strlen(name);
    for (size_t i = 0; i + nl < n; i++) {
        if ((i == 0 || attrs[i - 1] == ' ' || attrs[i - 1] == '\t' || attrs[i - 1] == '\n') && istarts(attrs + i, name)) {
            size_t j = i + nl;
            while (j < n && attrs[j] == ' ') j++;
            if (j >= n || attrs[j] != '=') continue;
            j++;
            while (j < n && attrs[j] == ' ') j++;
            char q = j < n && (attrs[j] == '"' || attrs[j] == '\'') ? attrs[j++] : 0;
            size_t o = 0;
            for (; j < n && (q ? attrs[j] != q : attrs[j] != ' ' && attrs[j] != '>'); j++) {
                if (attrs[j] == '&') {                          // &amp; gibi varlıklar
                    size_t used; uint32_t cp = entity(attrs + j, &used);
                    if (used && cp < 128) { if (o + 1 < on) out[o++] = (char)cp; j += used - 1; continue; }
                }
                if (o + 1 < on) out[o++] = attrs[j];
            }
            out[o] = 0;
            return true;
        }
    }
    return false;
}

// Resim kutusu: satır içinde w x h yer ayırır (boyut bilinmiyorsa yüklenmiş resimden, o da yoksa açıklama
// kadar). Sığmazsa oranı korunarak küçültülür.
static void image(struct lay *l, const char *url, int w, int h, const char *alt) {
    struct doc *d = l->d;
    int idx = -1;
    for (int i = 0; i < d->nimgs; i++) if (!strcmp(d->imgs[i].url, url)) { idx = i; break; }
    if (idx < 0) {
        struct image_ent *e = grow(d->imgs, &d->cimgs, d->nimgs + 1, sizeof *e);
        if (!e) return;
        d->imgs = e;
        idx = d->nimgs++;
        memset(&e[idx], 0, sizeof *e);
        copy(e[idx].url, url, URL_MAX);
    }
    struct image_ent *e = &d->imgs[idx];
    if ((!w || !h) && e->state == IMG_DONE && e->ow) {          // yüklenmiş: gerçek boyut
        if (!w && !h) { w = e->ow; h = e->oh; }
        else if (!w) w = e->ow * h / e->oh;
        else h = e->oh * w / e->ow;
    }
    char t[140];
    int tl = snprintf(t, sizeof t, "[%s]", alt[0] ? alt : "resim");
    if (!w || !h) {                                             // boyut yok: açıklama kadar yer, sonra yeniden dizilir
        w = chars(t, (size_t)tl) * 8 + 4;
        h = LINE;
        e->alt_sized = true;
    }
    int avail = l->right - l->indent;
    if (w > avail) { h = h * avail / w; w = avail; }
    if (h < 1) h = 1;
    start_content(l);
    if (l->want_bullet) { l->want_bullet = false; bullet(l); }
    bool sp = l->space && !l->line_start;
    if (!l->line_start && l->x + (sp ? 8 : 0) + w > l->right) { newline(l); sp = false; }
    if (sp) l->x += 8;
    struct run *nr = grow(d->runs, &d->cruns, d->nruns + 1, sizeof *nr);
    if (!nr) return;
    d->runs = nr;
    size_t off = pool_add(d, t, (size_t)tl);
    int link = l->nlink ? l->link[l->nlink - 1] : -1;
    d->runs[d->nruns++] = (struct run){ l->x, l->y, w, 1, C_DIM, F_ITALIC, link, off, (size_t)tl, -1, idx, h };
    l->cur = -1;
    l->x += w;
    if (l->line_h < h + 4) l->line_h = h + 4;
    l->line_start = false;
    l->space = false;
    l->sep = false;
}

// Değersiz öznitelik var mı (hidden, checked)
static bool hidden_attr(const char *attrs, size_t an, const char *name) {
    size_t nl = strlen(name);
    for (size_t i = 0; i + nl <= an; i++)
        if ((i == 0 || attrs[i - 1] == ' ' || attrs[i - 1] == '\n' || attrs[i - 1] == '\t') && istarts(attrs + i, name)
            && (i + nl == an || attrs[i + nl] == ' ' || attrs[i + nl] == '=' || attrs[i + nl] == '/' || attrs[i + nl] == '>'
                || attrs[i + nl] == '\n'))
            return true;
    return false;
}

// hidden özniteliği ya da satır içi display:none
static bool hidden_el(const char *attrs, size_t an) {
    char v[160];
    if (hidden_attr(attrs, an, "hidden")) return true;
    if (attr(attrs, an, "style", v, sizeof v)) {
        char c[160]; size_t o = 0;
        for (char *p = v; *p && o + 1 < sizeof c; p++) if (*p != ' ') c[o++] = lower(*p);
        c[o] = 0;
        if (strstr(c, "display:none") || strstr(c, "visibility:hidden")) return true;
    }
    return false;
}

static bool menu_like(const char *name, const char *attrs, size_t an) {
    if (!strcmp(name, "nav")) return true;
    static const char *const ok[] = { "div", "ul", "ol", "section", "aside", "header", "footer", "span", "details", NULL };
    if (!tag_is(name, ok)) return false;
    char v[200];
    if (attr(attrs, an, "role", v, sizeof v) && (!strcmp(v, "navigation") || !strcmp(v, "menu") || !strcmp(v, "menubar")))
        return true;
    if (attr(attrs, an, "class", v, sizeof v)) {
        for (char *c = v; *c; c++) *c = lower(*c);
        if (strstr(v, "dropdown") || strstr(v, "menu")) return true;
    }
    return false;
}

static void tag(struct lay *l, const char *name, bool close, const char *attrs, size_t an) {
    struct doc *d = l->d;
    if (tag_is(name, skips)) { if (close) { if (l->skip) l->skip--; } else l->skip++; return; }
    if (!strcmp(name, "title")) { l->in_title = !close; return; }
    if (l->skip) return;
    char id[64];
    if (!close && (attr(attrs, an, "id", id, sizeof id) || (!strcmp(name, "a") && attr(attrs, an, "name", id, sizeof id))) && id[0]) {
        struct anchor *a = grow(d->anchors, &d->canchors, d->nanchors + 1, sizeof *a);
        if (a) { d->anchors = a; copy(a[d->nanchors].id, id, sizeof a->id); a[d->nanchors++].y = l->y + (l->line_start ? l->gap : 0); }
    }
    // Menü gibi öğeler (<nav>, role=navigation/menu, sınıfında "menu"/"dropdown"): içleri tek paragraf.
    // Kapanışı bulmak için aynı adlı etiketler sayılır (en çok 8 iç içe).
    // Önce yeni menü mü (iç içe aynı adlı menü dıştakinin sayacını artırmamalı), sonra açık olanın sayacı
    if (!close && l->nnavel < 8 && menu_like(name, attrs, an)) {
        if (!l->nav) block(l, 6);                                // iç içe menü: aynı paragrafta kalır
        copy(l->navname[l->nnavel], name, sizeof l->navname[0]);
        l->navdepth[l->nnavel++] = 1;
        l->nav++;
        return;
    }
    if (l->nnavel && !strcmp(name, l->navname[l->nnavel - 1])) {
        if (!close) l->navdepth[l->nnavel - 1]++;
        else if (--l->navdepth[l->nnavel - 1] == 0) { l->nnavel--; if (l->nav) l->nav--; if (!l->nav) block(l, 6); return; }
    }
    // Menü içinde bloklar ve listeler satır kırmaz: öğeler aynı satırda " | " ile ayrılır
    static const char *const nav_breaks[] = { "li", "ul", "ol", "div", "p", "h1", "h2", "h3", "h4", "h5", "h6", "dd", "dt",
                                              "section", "header", "footer", "tr", "br", NULL };
    if (l->nav && tag_is(name, nav_breaks)) {
        if (!close && !l->line_start && !l->sep) { l->space = true; int c = l->nlink; l->nlink = 0; word(l, "|", 1); l->nlink = c; l->space = true; l->sep = true; }
        return;
    }
    if (!strcmp(name, "form")) {
        if (close) { l->form = -1; block(l, 0); return; }
        block(l, 0);
        struct form *f = grow(d->forms, &d->cforms, d->nforms + 1, sizeof *f);
        if (!f) return;
        d->forms = f;
        char act[URL_MAX] = "", method[8] = "";
        attr(attrs, an, "action", act, sizeof act);
        attr(attrs, an, "method", method, sizeof method);
        resolve(l->base, act[0] ? act : l->base, f[d->nforms].action, URL_MAX);
        f[d->nforms].post = istarts(method, "post");
        l->form = d->nforms++;
        return;
    }
    if (name[0] == 'h' && name[1] >= '1' && name[1] <= '6' && !name[2]) {
        int lv = name[1] - '0';
        if (!close) { block(l, lv <= 2 ? 18 : 14); l->heading = lv; l->line_h = LINE * scale_of(l); }
        else { block(l, 10); l->heading = 0; l->line_h = LINE; }
        return;
    }
    if (!strcmp(name, "p")) { block(l, 12); return; }
    if (!strcmp(name, "br")) {
        if (!close) { start_content(l); if (l->line_start) l->y += l->line_h; else newline(l); }
        return;
    }
    if (!strcmp(name, "hr")) {
        block(l, 8);
        start_content(l);
        add_rect(d, l->indent, l->y + 4, l->right - l->indent, 1, C_RULE);
        l->y += 10;
        return;
    }
    if (!strcmp(name, "ul") || !strcmp(name, "ol")) {
        if (!close) {
            block(l, l->list_depth ? 0 : 10);
            if (l->list_depth < MAX_DEPTH) { l->ol[l->list_depth] = name[0] == 'o'; l->ol_num[l->list_depth] = 0; }
            l->list_depth++;
            l->indent += 28;
            l->x = l->indent;
        } else if (l->list_depth) {
            block(l, l->list_depth == 1 ? 10 : 0);
            l->list_depth--;
            l->indent -= 28;
            l->x = l->indent;
        }
        return;
    }
    if (!strcmp(name, "li")) {
        if (!close) { block(l, 3); l->want_bullet = true; }
        else block(l, 0);
        return;
    }
    if (!strcmp(name, "dd")) {
        if (!close) { block(l, 0); l->indent += 28; l->x = l->indent; }
        else { block(l, 0); l->indent -= 28; if (l->indent < MARGIN) l->indent = MARGIN; l->x = l->indent; }
        return;
    }
    if (!strcmp(name, "blockquote")) {
        if (!close) {
            block(l, 10);
            start_content(l);
            if (l->nquote < MAX_DEPTH) l->quote_y[l->nquote] = l->y;
            l->nquote++;
            l->indent += 24;
            l->x = l->indent;
        } else if (l->nquote) {
            block(l, 10);
            l->nquote--;
            l->indent -= 24;
            l->x = l->indent;
            if (l->nquote < MAX_DEPTH) add_rect(d, l->indent + 6, l->quote_y[l->nquote], 3, l->y - l->quote_y[l->nquote], C_QUOTE);
        }
        return;
    }
    if (!strcmp(name, "pre")) {
        if (!close) { block(l, 10); l->pre++; l->code++; }
        else { if (l->pre) l->pre--; if (l->code) l->code--; block(l, 10); }
        return;
    }
    if (!strcmp(name, "tr")) { block(l, 2); l->row_first = true; return; }
    if (!strcmp(name, "td") || !strcmp(name, "th")) {
        if (!close) {
            if (!l->row_first) { l->space = true; word(l, " ", 1); l->space = true; }
            l->row_first = false;
            if (name[1] == 'h') l->bold++;
        } else if (name[1] == 'h' && l->bold) l->bold--;
        return;
    }
    if (tag_is(name, blocks)) { block(l, 0); return; }
    if (!strcmp(name, "b") || !strcmp(name, "strong")) { if (close) { if (l->bold) l->bold--; } else l->bold++; return; }
    if (!strcmp(name, "i") || !strcmp(name, "em") || !strcmp(name, "cite") || !strcmp(name, "var") || !strcmp(name, "dfn")) {
        if (close) { if (l->italic) l->italic--; } else l->italic++;
        return;
    }
    if (!strcmp(name, "u") || !strcmp(name, "ins")) { if (close) { if (l->uline) l->uline--; } else l->uline++; return; }
    if (!strcmp(name, "s") || !strcmp(name, "strike") || !strcmp(name, "del")) {
        if (close) { if (l->strike) l->strike--; } else l->strike++;
        return;
    }
    if (!strcmp(name, "code") || !strcmp(name, "kbd") || !strcmp(name, "samp") || !strcmp(name, "tt")) {
        if (close) { if (l->code) l->code--; } else l->code++;
        return;
    }
    if (!strcmp(name, "a")) {
        if (close) { if (l->nlink) l->nlink--; return; }
        char href[URL_MAX], abs[URL_MAX];
        int idx = -1;
        if (attr(attrs, an, "href", href, sizeof href) && href[0] && !starts(href, "javascript:")) {
            resolve(l->base, href, abs, sizeof abs);
            idx = add_link(d, abs);
        }
        if (l->nlink < MAX_DEPTH) l->link[l->nlink++] = idx;
        return;
    }
    if (!strcmp(name, "img") && !close) {
        char alt[128] = "", src[URL_MAX] = "", ws[16] = "", hs[16] = "";
        attr(attrs, an, "alt", alt, sizeof alt);
        if (!attr(attrs, an, "src", src, sizeof src) || !src[0] || starts(src, "data:"))
            if (!attr(attrs, an, "data-src", src, sizeof src)) src[0] = 0;
        int w = attr(attrs, an, "width", ws, sizeof ws) && !strchr(ws, '%') ? atoi(ws) : 0;
        int h = attr(attrs, an, "height", hs, sizeof hs) && !strchr(hs, '%') ? atoi(hs) : 0;
        size_t sl = strlen(src);
        bool svg = sl > 4 && (!strcmp(src + sl - 4, ".svg") || strstr(src, ".svg?"));
        if (!src[0] || svg || starts(src, "data:") || (w && w <= 2) || (h && h <= 2) || l->in_title) {
            if (alt[0]) {                                       // gösterilemiyor: açıklaması
                char t[140];
                snprintf(t, sizeof t, "[%s]", alt);
                l->italic++;
                text(l, t, strlen(t));
                l->italic--;
            }
            return;
        }
        char abs[URL_MAX];
        resolve(l->base, src, abs, sizeof abs);
        image(l, abs, w, h, alt);
        return;
    }
    if (!strcmp(name, "input") && !close) {
        char type[16] = "text", val[256] = "", nm[64] = "", ph[64] = "", sz[8] = "";
        attr(attrs, an, "type", type, sizeof type);
        for (char *c = type; *c; c++) *c = lower(*c);
        attr(attrs, an, "name", nm, sizeof nm);
        attr(attrs, an, "value", val, sizeof val);
        bool checkbox = !strcmp(type, "checkbox") || !strcmp(type, "radio");
        if (checkbox) {                                         // işaretliyse gizli alan gibi gönderilir
            if (!hidden_attr(attrs, an, "checked")) return;
            if (!val[0]) copy(val, "on", sizeof val);
        }
        if (!strcmp(type, "image") || !strcmp(type, "file") || !strcmp(type, "reset")) return;
        bool submit = !strcmp(type, "submit") || !strcmp(type, "button");
        if (l->form < 0 && !submit && !checkbox && strcmp(type, "hidden")) { /* formsuz kutu: yine gösterilir */ }
        struct field *f = grow(d->fields, &d->cfields, d->nfields + 1, sizeof *f);
        if (!f) return;
        d->fields = f;
        struct field *nf = &f[d->nfields];
        memset(nf, 0, sizeof *nf);
        nf->form = l->form;
        nf->type = !strcmp(type, "hidden") || checkbox ? FLD_HIDDEN : submit ? FLD_SUBMIT : FLD_TEXT;
        if (!strcmp(type, "button")) nf->form = -1;             // betikli düğme: gönderemez
        copy(nf->name, nm, sizeof nf->name);
        copy(nf->value, val, sizeof nf->value);
        int idx = d->nfields++;
        if (nf->type == FLD_HIDDEN) return;
        char t[300];
        if (nf->type == FLD_SUBMIT) snprintf(t, sizeof t, "[ %s ]", val[0] ? val : "Gönder");
        else {
            attr(attrs, an, "placeholder", ph, sizeof ph);
            if (!ph[0]) attr(attrs, an, "aria-label", ph, sizeof ph);
            copy(nf->hint, ph, sizeof nf->hint);
            int w = attr(attrs, an, "size", sz, sizeof sz) ? atoi(sz) : 0;
            if (w < 8 || w > 60) w = 28;
            // Metin dökümü için: değer ya da ipucu, kutu genişliğine doldurulmuş
            const char *show = val[0] ? val : ph;
            int k = snprintf(t, sizeof t, "[%s", show);
            int c = chars(t, (size_t)k);
            while (c < w + 1 && k + 2 < (int)sizeof t) { t[k++] = '_'; c++; }
            t[k++] = ']'; t[k] = 0;
        }
        int save = l->button;
        l->button = idx;
        l->space = true;
        l->code++;
        word(l, t, strlen(t));
        l->code--;
        l->button = save;
        l->cur = -1;
        l->space = true;
        return;
    }
    if (!strcmp(name, "button")) {
        if (close) { if (l->button >= 0) { l->cur = -1; l->button = -1; l->code--; l->space = true; } return; }
        char type[16] = "submit", nm[64] = "", val[128] = "";
        attr(attrs, an, "type", type, sizeof type);
        attr(attrs, an, "name", nm, sizeof nm);
        attr(attrs, an, "value", val, sizeof val);
        struct field *f = grow(d->fields, &d->cfields, d->nfields + 1, sizeof *f);
        if (!f) return;
        d->fields = f;
        struct field *nf = &f[d->nfields];
        memset(nf, 0, sizeof *nf);
        nf->form = istarts(type, "submit") ? l->form : -1;
        nf->type = FLD_SUBMIT;
        copy(nf->name, nm, sizeof nf->name);
        copy(nf->value, val, sizeof nf->value);
        if (l->button < 0) { l->button = d->nfields; l->code++; l->cur = -1; }
        d->nfields++;
        l->space = true;
        return;
    }
}

static void layout(struct doc *d, const char *html, size_t n, const char *base, int width, bool plain) {
    struct lay *l = calloc(1, sizeof *l);
    if (!l) return;
    if (d->src != html) {                                       // kaynağı sakla (resimler gelince yeniden dizilir)
        free(d->src);
        d->src = malloc(n + 1);
        if (d->src) { memcpy(d->src, html, n); d->src[n] = 0; d->srclen = n; }
        d->plain = plain;
        copy(d->base, base, sizeof d->base);
    }
    l->d = d;
    l->right = width - MARGIN;
    l->x = l->indent = MARGIN;
    l->y = 16;
    l->line_h = LINE;
    l->line_start = true;
    l->cur = -1;
    l->form = l->button = -1;
    copy(l->base, base, sizeof l->base);
    if (plain) { l->pre = 1; text(l, html, n); }
    const char *p = html, *end = html + n;
    char hide_name[16] = "";
    int hide_depth = 0;
    while (!plain && p < end) {
        if (*p == '<') {
            if (p + 4 <= end && !strncmp(p, "<!--", 4)) {
                const char *e = strstr(p + 4, "-->");
                p = e ? e + 3 : end;
                continue;
            }
            if (p + 1 < end && (p[1] == '!' || p[1] == '?')) {
                while (p < end && *p != '>') p++;
                p++;
                continue;
            }
            bool close = p + 1 < end && p[1] == '/';
            const char *q = p + 1 + close;
            if (q < end && ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z'))) {
                char name[16];
                size_t nl = 0;
                while (q < end && ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '-')) {
                    if (nl + 1 < sizeof name) name[nl++] = lower(*q);
                    q++;
                }
                name[nl] = 0;
                const char *as = q;
                char quote = 0;
                while (q < end && (quote || *q != '>')) {
                    if (quote) { if (*q == quote) quote = 0; }
                    else if (*q == '"' || *q == '\'') quote = *q;
                    q++;
                }
                bool self = q > as && q[-1] == '/';
                p = q < end ? q + 1 : end;
                // Gizli öğe (hidden, style="display:none"): kapanışına kadar atlanır
                if (hide_depth) {
                    if (!strcmp(name, hide_name)) hide_depth += close ? -1 : (self ? 0 : 1);
                    continue;
                }
                if (!close && hidden_el(as, (size_t)(q - as))) {
                    static const char *const voids[] = { "input", "img", "br", "hr", "meta", "link", "source", "wbr", NULL };
                    if (!self && !tag_is(name, voids)) { copy(hide_name, name, sizeof hide_name); hide_depth = 1; }
                    continue;
                }
                tag(l, name, close, as, (size_t)(q - as));
                if (self && !close) tag(l, name, true, as, 0);
                // script/style gibi ham metinli etiketler: kapanışa kadar atla
                if (!close && (!strcmp(name, "script") || !strcmp(name, "style") || !strcmp(name, "textarea"))) {
                    char want[20];
                    snprintf(want, sizeof want, "</%s", name);
                    const char *e = p;
                    while (e < end && !istarts(e, want)) e++;
                    p = e;
                }
                continue;
            }
        }
        // Metin: sonraki '<' etiketine kadar; varlıklar çözülür, yazı tipinde olmayanlar çevrilir
        const char *e = p;
        while (e < end && !(*e == '<' && e + 1 < end && (e[1] == '/' || e[1] == '!' || e[1] == '?' ||
               (e[1] >= 'a' && e[1] <= 'z') || (e[1] >= 'A' && e[1] <= 'Z')))) e++;
        if (e == p) e++;
        if (hide_depth) { p = e; continue; }
        size_t cap = (size_t)(e - p) * 3 + 8;
        char *buf = malloc(cap);
        if (!buf) break;
        size_t bl = 0;
        for (const char *s = p; s < e && bl + 8 < cap; ) {
            uint32_t cp;
            if (*s == '&') {
                size_t used;
                cp = entity(s, &used);
                if (used) s += used; else { cp = '&'; s++; }
            } else cp = utf8_next(&s);
            if (cp == 0xA0) { buf[bl++] = (char)0xC2; buf[bl++] = (char)0xA0; continue; }   // bölünmez boşluk
            if (has_glyph(cp) || cp == '\n' || cp == '\t' || cp == '\r') bl += (size_t)utf8_put(buf + bl, cp);
            else {
                const char *t = translit(cp);
                if (!t) t = "\x02";                          // çizilemeyen harf: kelime bütünüyle öyleyse atılır
                size_t tl = strlen(t);
                if (bl + tl + 1 < cap) { memcpy(buf + bl, t, tl); bl += tl; }
            }
        }
        // Bölünmez boşluk kelime içinde boşluk olarak kalsın
        for (size_t i = 0; i + 1 < bl; i++) if ((unsigned char)buf[i] == 0xC2 && (unsigned char)buf[i + 1] == 0xA0) {
            buf[i] = ' ';
            memmove(buf + i + 1, buf + i + 2, bl - i - 2);
            bl--;
            // kelime ayırıcı sayılmasın diye geçici işaret: 0x01
            buf[i] = 0x01;
        }
        text(l, buf, bl);
        free(buf);
        p = e;
    }
    if (!l->line_start) newline(l);
    d->height = l->y + 24;
    copy(d->title, l->title, sizeof d->title);
    // 0x01 işaretlerini boşluğa çevir
    for (size_t i = 0; i < d->plen; i++) if (d->pool[i] == 0x01) d->pool[i] = ' ';
    free(l);
}

// ---- sekmeler ve yükleme ----------------------------------------------------------------------------

struct tab {
    char url[URL_MAX];
    char title[128];
    char *hist[HIST_MAX]; int nhist, hpos;
    struct doc doc;
    int scroll;
    bool secure;
};

static struct tab *tabs[MAX_TABS];
static int ntabs, cur_tab;
static struct canvas cv;
static int win = -1;
static char status[160];
static bool editing, select_all;
static char edit[URL_MAX];
static size_t edit_len, caret;
static int sb_drag = -1;            // kaydırma çubuğu sürüklenirken tutulan nokta
static int focus_field = -1;        // yazılan form kutusu (geçerli sekmenin belgesinde)
static size_t fcaret;
// Sayfada bul (Ctrl+F)
struct match { int run, start, len; };
static bool finding;
static char find_text[96];
static size_t find_len;
static struct match *matches;
static int nmatches, cmatches, cur_match;

static const char *page_yeni =
    "<html><head><title>Yeni sekme</title></head><body>"
    "<h1>Börü</h1><p>AnkaOS'un web tarayıcısı. Yukarıdaki adres çubuğuna bir adres ya da Vikipedi'de aranacak kelimeleri yaz.</p>"
    "<h3>Kısayollar</h3><ul>"
    "<li><a href=\"http://info.cern.ch/hypertext/WWW/TheProject.html\">İlk web sitesi (CERN, 1991)</a></li>"
    "<li><a href=\"https://example.com/\">example.com</a></li>"
    "<li><a href=\"https://tr.wikipedia.org/\">Vikipedi</a></li>"
    "<li><a href=\"https://text.npr.org/\">NPR (metin sürümü)</a></li>"
    "<li><a href=\"boru:yardim\">Börü yardımı</a></li>"
    "</ul></body></html>";

static const char *page_yardim =
    "<html><head><title>Börü yardımı</title></head><body><h1>Börü yardımı</h1>"
    "<h3>Tuşlar</h3><ul>"
    "<li><b>Ctrl+L</b>: adres çubuğu</li><li><b>Ctrl+T</b>: yeni sekme, <b>Ctrl+W</b>: sekmeyi kapat</li>"
    "<li><b>Ctrl+Tab</b>: sonraki sekme, <b>Tab / Shift+Tab</b>: sonraki / önceki form kutusu</li><li><b>Ctrl+R</b>: yenile, <b>Backspace</b>: geri</li>"
    "<li><b>Oklar, PgUp/PgDn, boşluk, Home/End, fare tekerleği</b>: kaydır</li>"
    "<li><b>Ctrl+F</b>: sayfada bul (Enter / aşağı ok: sonraki, yukarı ok: önceki, Esc: kapat)</li>"
    "<li>Form kutusuna tıkla, yaz, <b>Enter</b>: gönder (GET)</li>"
    "<li>Fareyle sürükle: yazı seç, <b>Ctrl+C</b>: kopyala (seçim yoksa adres), <b>Ctrl+V</b>: yapıştır</li></ul>"
    "<h3>İndirme</h3><p>Gösterilemeyen dosyalar (zip, program, PDF...) <code>/ev/indirilenler</code>'e kaydedilir. "
    "Arşivleri Dosyalar'da <b>Enter</b> ya da terminalde <code>acar</code> açar.</p>"
    "<h3>Sınırlar</h3><p>Börü HTML'i betik (JavaScript) ve stil (CSS) olmadan gösterir. Resimlerden PNG ve JPEG "
    "görünür (SVG, GIF ve WebP yerine açıklamaları yazılır). Bağlantılar HTTP/1.0 ile, HTTPS'te TLS 1.2 ile açılır.</p>"
    "<p>Yerel dosya: adres çubuğuna <code>/belgeler/sayfa.html</code> gibi bir yol yaz.</p></body></html>";

static void error_page(struct doc *d, const char *url, const char *msg) {
    char host[128], html[1024];
    url_host(url, host, sizeof host);
    snprintf(html, sizeof html, "<html><head><title>%s</title></head><body><h1>Bu siteye ulaşılamıyor</h1>"
             "<p><b>%s</b> açılamadı.</p><p>%s</p><p>Adresi kontrol et ya da <b>Ctrl+R</b> ile yeniden dene.</p></body></html>",
             host, host, msg);
    layout(d, html, strlen(html), url, PAGE_W, false);
}

static bool header(const char *raw, const char *body, const char *name, char *out, size_t n);

// Gösterilemeyen dosya: /ev/indirilenler'e kaydet (Chrome gibi), sonucu bir sayfada göster
#define DL_DIR "/ev/indirilenler"
static void save_download(struct doc *d, const char *url, const struct http_response *r, const char *ctype) {
    char name[96] = "", hv[256];
    if (header(r->raw, r->body, "content-disposition", hv, sizeof hv)) {      // filename="ad.zip"
        char *f = strstr(hv, "filename=");
        if (f) {
            f += 9;
            if (*f == '"') f++;
            size_t k = 0;
            while (*f && *f != '"' && *f != ';' && k + 1 < sizeof name) name[k++] = *f++;
            name[k] = 0;
        }
    }
    if (!name[0]) {                                                          // adresin son parçası
        const char *e = url, *b;
        while (*e && *e != '?' && *e != '#') e++;
        b = e;
        while (b > url && b[-1] != '/') b--;
        if (b > url + 8 && e > b) snprintf(name, sizeof name, "%.*s", (int)(e - b), b);
    }
    for (char *c = name; *c; c++)
        if (!((unsigned char)*c >= 0x80 || (*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || strchr(".-_ ()+", *c))) *c = '_';
    if (!name[0] || name[0] == '.') snprintf(name, sizeof name, "indirilen");
    mkdir(DL_DIR, true);
    char path[192];
    snprintf(path, sizeof path, DL_DIR "/%s", name);
    struct anka_stat st;
    const char *dot = strrchr(name, '.');
    for (int i = 2; stat(path, &st) == 0 && i < 1000; i++) {                 // "ad (2).zip"
        if (dot && dot != name) snprintf(path, sizeof path, DL_DIR "/%.*s (%d)%s", (int)(dot - name), name, i, dot);
        else snprintf(path, sizeof path, DL_DIR "/%s (%d)", name, i);
    }
    bool ok = file_write(path, r->body, r->len, false) >= 0;
    char html[1400];
    size_t pl = strlen(path);
    bool arch = (pl > 4 && !strcmp(path + pl - 4, ".zip")) || (pl > 3 && !strcmp(path + pl - 3, ".gz")) ||
                (pl > 4 && (!strcmp(path + pl - 4, ".tgz") || !strcmp(path + pl - 4, ".tar")));
    if (ok) {
        unsigned long kb = (unsigned long)(r->len + 1023) / 1024;
        snprintf(html, sizeof html, "<html><head><title>İndirildi: %s</title></head><body><h1>İndirildi</h1>"
                 "<p><b>%s</b> (%lu KB, %s)</p><p>Kaydedildiği yer: <code>%s</code></p>%s"
                 "<p>Dosyalar'da: <code>" DL_DIR "</code></p></body></html>",
                 name, name, kb, ctype, path,
                 arch ? "<p>Bu bir arşiv: Dosyalar'da üzerine gelip <b>Enter</b>'a bas ya da terminalde <code>acar dosya</code>.</p>" : "");
        eprintf("boru: indirildi: %s (%lu bayt)\n", path, (unsigned long)r->len);
    } else {
        snprintf(html, sizeof html, "<html><head><title>İndirilemedi</title></head><body><h1>İndirilemedi</h1>"
                 "<p><code>%s</code> yazılamadı (disk dolu ya da salt okunur olabilir).</p></body></html>", path);
    }
    layout(d, html, strlen(html), url, PAGE_W, false);
}

// Başlıklarda ad: değer (büyük/küçük harf duyarsız); raw = cevabın tamamı
static bool header(const char *raw, const char *body, const char *name, char *out, size_t n) {
    size_t nl = strlen(name);
    for (const char *p = raw; p && p < body; p = strchr(p, '\n')) {
        if (*p == '\n') p++;
        if (istarts(p, name) && p[nl] == ':') {
            p += nl + 1;
            while (*p == ' ') p++;
            size_t o = 0;
            while (*p && *p != '\r' && *p != '\n' && o + 1 < n) out[o++] = *p++;
            out[o] = 0;
            return true;
        }
    }
    return false;
}

#define BTN_BACK 8
#define BTN_FWD 44
#define BTN_RELOAD 80

static bool loading, load_cancel;   // yükleme sürüyor / kullanıcı durdurdu (Esc ya da X)

// url'yi yükleyip d'ye dizer; final: yönlendirmelerden sonraki adres. false: kullanıcı durdurdu
static bool fetch(const char *url, struct doc *d, char *final, size_t fn, int width) {
    copy(final, url, fn);
    doc_free(d);
    if (starts(url, "boru:")) {
        const char *html = !strcmp(url, "boru:yardim") ? page_yardim : page_yeni;
        layout(d, html, strlen(html), url, width, false);
        return true;
    }
    if (url[0] == '/') {
        size_t len; long err;
        char path[URL_MAX];
        copy(path, url, sizeof path);
        char *frag = strchr(path, '#'); if (frag) *frag = 0;
        url = path;
        char *b = read_all(url, &len, &err);
        if (!b) { error_page(d, url, strerror(err)); return true; }
        size_t ul; char *u = to_utf8(b, len, &ul);
        size_t pl = strlen(url);
        bool plain = !(pl > 5 && (!strcmp(url + pl - 5, ".html") || !strcmp(url + pl - 4, ".htm")));
        layout(d, u ? u : b, u ? ul : len, url, width, plain);
        free(u);
        free(b);
        if (!d->title[0]) { const char *base = url; for (const char *s = url; *s; s++) if (*s == '/') base = s + 1; copy(d->title, base, sizeof d->title); }
        return true;   // final: parçalı (#) özgün adres kalır
    }
    char cur[URL_MAX];
    copy(cur, url, sizeof cur);
    for (int hop = 0; hop < 6; hop++) {
        char req[URL_MAX * 3];
        url_for_request(cur, req, sizeof req);
        struct http_response r;
        if (http_get(req, &r, false) < 0) {
            if (load_cancel) return false;
            error_page(d, cur, http_error());
            copy(final, cur, fn);
            return true;
        }
        char loc[URL_MAX];
        if (r.status >= 300 && r.status < 400 && header(r.raw, r.body, "location", loc, sizeof loc)) {
            char next[URL_MAX];
            resolve(cur, loc, next, sizeof next);
            const char *frag = strchr(cur, '#');               // yönlendirme parçayı (#) korur
            if (frag && !strchr(next, '#')) { size_t nl = strlen(next); snprintf(next + nl, sizeof next - nl, "%s", frag); }
            copy(cur, next, sizeof cur);
            http_free(&r);
            continue;
        }
        copy(final, cur, fn);
        char ctype[96] = "text/html";
        header(r.raw, r.body, "content-type", ctype, sizeof ctype);
        for (char *c = ctype; *c; c++) *c = lower(*c);
        bool html = strstr(ctype, "html") != NULL, plain = starts(ctype, "text/") && !html;
        if (!html && !plain && r.status < 400) {
            save_download(d, cur, &r, ctype);
        } else if (!html && !plain) {
            error_page(d, cur, r.status_line);
        } else {
            size_t ul; char *u = to_utf8(r.body, r.len, &ul);
            layout(d, u ? u : r.body, u ? ul : r.len, cur, width, plain);
            free(u);
            if (!r.len && r.status >= 400) { doc_free(d); error_page(d, cur, r.status_line); }
        }
        http_free(&r);
        if (!d->title[0]) url_host(cur, d->title, sizeof d->title);
        return true;
    }
    error_page(d, cur, "Çok fazla yönlendirme");
    return true;
}

static void draw(void);
static void draw_findbar(void);

static void hist_push(struct tab *t, const char *url) {
    for (int i = t->hpos + 1; i < t->nhist; i++) free(t->hist[i]);
    t->nhist = t->hpos + 1;
    if (t->nhist == HIST_MAX) { free(t->hist[0]); memmove(t->hist, t->hist + 1, (HIST_MAX - 1) * sizeof *t->hist); t->nhist--; }
    char *c = malloc(strlen(url) + 1);
    if (!c) return;
    strcpy(c, url);
    t->hist[t->nhist++] = c;
    t->hpos = t->nhist - 1;
}

// %XX çözülmüş karşılaştırma (Vikipedi bağlantıları kodlu, id'ler değil)
static void pct_decode(const char *s, char *out, size_t n) {
    size_t o = 0;
    for (; *s && o + 1 < n; s++) {
        int h1, h2;
        if (*s == '%' && s[1] && s[2]
            && (h1 = s[1] >= '0' && s[1] <= '9' ? s[1] - '0' : (s[1] | 32) >= 'a' && (s[1] | 32) <= 'f' ? (s[1] | 32) - 'a' + 10 : -1) >= 0
            && (h2 = s[2] >= '0' && s[2] <= '9' ? s[2] - '0' : (s[2] | 32) >= 'a' && (s[2] | 32) <= 'f' ? (s[2] | 32) - 'a' + 10 : -1) >= 0) {
            out[o++] = (char)(h1 * 16 + h2);
            s += 2;
        } else out[o++] = *s;
    }
    out[o] = 0;
}

static void scroll_to(struct tab *t, int y);

// #parça varsa o kimlikli öğeye kaydırır
static bool go_anchor(struct tab *t, const char *url) {
    const char *h = strchr(url, '#');
    if (!h || !h[1]) return false;
    char want[128], id[128];
    pct_decode(h + 1, want, sizeof want);
    for (int i = 0; i < t->doc.nanchors; i++) {
        pct_decode(t->doc.anchors[i].id, id, sizeof id);
        if (!strcmp(id, want)) { scroll_to(t, t->doc.anchors[i].y - 8); return true; }
    }
    return false;
}

static void find_update(struct tab *t, bool jump);

// Yüklerken (net_progress): pencere olaylarına bak, ara ara çiz. Eski sayfa yerinde kalır ve kaydırılabilir;
// Esc ya da durdur (X) düğmesi yüklemeyi keser, pencere kapatılırsa program biter.
static void scroll_to(struct tab *t, int y);
static char load_host[128];
static uint64_t load_drawn;

static bool on_progress(long got) {
    struct tab *t = tabs[cur_tab];
    struct win_event ev;
    while (win_event(win, &ev, 0)) {
        if (ev.type == EV_CLOSE) exit(0);
        if (ev.type == EV_KEY && ev.a == 27) load_cancel = true;
        else if (ev.type == EV_DOWN && ev.b >= TAB_H && ev.b < TOP && ev.a >= BTN_RELOAD && ev.a < BTN_RELOAD + 32) load_cancel = true;
        else if (ev.type == EV_WHEEL) scroll_to(t, t->scroll + ev.c * 3 * LINE);
        else if (ev.type == EV_KEY && (ev.a == TUS_ASAGI || ev.a == TUS_YUKARI))
            scroll_to(t, t->scroll + (ev.a == TUS_ASAGI ? 40 : -40));
        else if (ev.type == EV_KEY && (ev.a == TUS_SAYFA_ASAGI || ev.a == TUS_SAYFA_YUKARI))
            scroll_to(t, t->scroll + (ev.a == TUS_SAYFA_ASAGI ? 1 : -1) * (VIEW_H - 40));
        else continue;
        load_drawn = 0;                                         // hemen yeniden çiz
    }
    uint64_t now = uptime_ms();
    if (now - load_drawn >= 120) {
        if (got > 0) snprintf(status, sizeof status, "Yükleniyor: %s (%ld KB)  -  Esc: durdur", load_host, got / 1024);
        else snprintf(status, sizeof status, "Bekleniyor: %s  -  Esc: durdur", load_host);
        draw();
        load_drawn = now;
    }
    return !load_cancel;
}

// false: kullanıcı durdurdu (sekmenin sayfası ve adresi eskisi gibi kalır)
static bool navigate(struct tab *t, const char *url, bool push) {
    focus_field = -1;
    editing = false;
    char old_url[URL_MAX];
    copy(old_url, t->url, sizeof old_url);
    copy(t->url, url, sizeof t->url);
    url_host(url, load_host, sizeof load_host);
    snprintf(status, sizeof status, "Bağlanılıyor: %s  -  Esc: durdur", load_host);
    loading = true;
    load_cancel = false;
    draw();
    load_drawn = uptime_ms();
    struct doc nd = { 0 };
    char final[URL_MAX];
    net_progress = win >= 0 ? on_progress : NULL;
    bool ok = fetch(url, &nd, final, sizeof final, PAGE_W);
    net_progress = NULL;
    loading = false;
    status[0] = 0;
    t = tabs[cur_tab];                                          // (yüklerken sekme değişmez; yine de)
    if (!ok) {
        doc_free(&nd);
        copy(t->url, old_url, sizeof t->url);
        snprintf(status, sizeof status, "Durduruldu");
        eprintf("boru: durduruldu: %s\n", url);                // terminalden açıldıysa (testler de bakar)
        return false;
    }
    doc_free(&t->doc);
    t->doc = nd;
    copy(t->url, final, sizeof t->url);
    copy(t->title, t->doc.title, sizeof t->title);
    t->secure = starts(final, "https://");
    t->scroll = 0;
    go_anchor(t, final);
    if (finding) find_update(t, true);
    if (push) hist_push(t, final);
    else if (t->hpos >= 0 && t->hpos < t->nhist) {             // geri/ileri: yönlendirilmiş adresi kaydet
        char *c = malloc(strlen(final) + 1);
        if (c) { strcpy(c, final); free(t->hist[t->hpos]); t->hist[t->hpos] = c; }
    }
    return true;
}

static struct tab *new_tab(const char *url) {
    if (ntabs == MAX_TABS) { snprintf(status, sizeof status, "En fazla %d sekme açılabilir", MAX_TABS); return NULL; }
    struct tab *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->hpos = -1;
    tabs[ntabs] = t;
    cur_tab = ntabs++;
    if (!navigate(t, url, true)) navigate(t, "boru:yeni", true);
    return t;
}

static void close_tab(int i) {
    struct tab *t = tabs[i];
    doc_free(&t->doc);
    for (int k = 0; k < t->nhist; k++) free(t->hist[k]);
    free(t);
    memmove(tabs + i, tabs + i + 1, (size_t)(ntabs - i - 1) * sizeof *tabs);
    ntabs--;
    if (cur_tab >= ntabs) cur_tab = ntabs - 1;
    else if (cur_tab > i) cur_tab--;
}

// ---- çizim ------------------------------------------------------------------------------------------

static void glyph_style(int x, int y, uint32_t cp, uint32_t color, uint8_t flags) {
    if (flags & F_ITALIC) {                                     // eğik: üst satırlar sağa kayar
        const uint8_t *g = font_glyph(cp);
        for (int row = 0; row < 16; row++) {
            int sh = (15 - row) / 5;
            uint8_t bits = g[row];
            for (int col = 0; col < 8; col++)
                if (bits & (0x80 >> col)) {
                    cv_fill(&cv, x + col + sh - 1, y + row, 1, 1, color);
                    if (flags & F_BOLD) cv_fill(&cv, x + col + sh, y + row, 1, 1, color);
                }
        }
        return;
    }
    cv_glyph(&cv, x, y, cp, color);
    if (flags & F_BOLD) cv_glyph(&cv, x + 1, y, cp, color);
}

static void draw_image(const struct doc *d, const struct run *r, int y);
static bool sel_range_in(int i, int n, int *s, int *e);

static void draw_field(const struct doc *d, const struct run *r, int idx, int y) {
    const struct field *f = &d->fields[r->field];
    bool focus = r->field == focus_field;
    if (f->type == FLD_TEXT) {
        cv_fill(&cv, r->x - 1, y - 2, r->w + 2, LINE + 3, focus ? C_FOCUS : 0x80868B);
        cv_fill(&cv, r->x + (focus ? 1 : 0), y - 1 + (focus ? 1 : 0), r->w - (focus ? 2 : 0), LINE + 1 - (focus ? 2 : 0), 0xFFFFFF);
        int maxc = r->w / 8 - 1;
        const char *v = f->value[0] ? f->value : f->hint;
        size_t vl = strlen(v);
        // Uzun değerde imlecin göründüğü son kısım
        const char *start = v;
        size_t upto = focus ? fcaret : vl;
        while (chars(start, (size_t)(v + upto - start)) > maxc - 1) { start++; while (((unsigned char)*start & 0xC0) == 0x80) start++; }
        char tmp[300];
        size_t k = 0;
        for (const char *p = start; *p && k + 4 < sizeof tmp && chars(tmp, k) < maxc; ) {
            const char *q = p; utf8_next(&q);
            memcpy(tmp + k, p, (size_t)(q - p)); k += (size_t)(q - p); p = q;
        }
        tmp[k] = 0;
        cv_text(&cv, r->x + 4, y, tmp, f->value[0] ? C_TEXT : 0x9AA0A6, 1);
        if (focus) cv_fill(&cv, r->x + 4 + chars(start, (size_t)(v + upto - start)) * 8 * (f->value[0] ? 1 : 0), y, 1, 16, C_TEXT);
        return;
    }
    // Düğme: gri kutu; yanındaki aynı düğmenin parçalarıyla birleşik görünür
    bool first = idx == 0 || d->runs[idx - 1].field != r->field || d->runs[idx - 1].y != r->y;
    bool last = idx + 1 >= d->nruns || d->runs[idx + 1].field != r->field || d->runs[idx + 1].y != r->y;
    int x0 = r->x - (first ? 6 : 8), x1 = r->x + r->w + (last ? 6 : 0);
    cv_fill(&cv, x0, y - 3, x1 - x0, LINE + 4, 0xDADCE0);
    cv_fill(&cv, x0 + (first ? 1 : 0), y - 2, x1 - x0 - (first ? 1 : 0) - (last ? 1 : 0), LINE + 2, 0xF1F3F4);
}

static void draw_run(const struct doc *d, const struct run *r, int oy, int idx) {
    int y = r->y - oy;
    if (r->img >= 0) { draw_image(d, r, y); return; }
    if (r->field >= 0) {
        draw_field(d, r, idx, y);
        if (d->fields[r->field].type == FLD_TEXT) return;
    } else if (r->flags & F_CODE) cv_fill(&cv, r->x - 1, y, r->w + 2, LINE * r->scale - 1, C_CODE_BG);
    for (int m = 0; m < nmatches; m++)                          // bulunanlar: sarı, seçili: turuncu
        if (matches[m].run == idx)
            cv_fill(&cv, r->x + matches[m].start * 8 * r->scale, y, matches[m].len * 8 * r->scale, LINE * r->scale - 1,
                    m == cur_match ? 0xFF9632 : 0xFFF176);
    {
        int ss, se, n = chars(d->pool + r->off, r->len);
        if (sel_range_in(idx, n, &ss, &se))
            cv_fill(&cv, r->x + ss * 8 * r->scale, y, (se - ss) * 8 * r->scale, LINE * r->scale - 1, 0xC6DAFC);
    }
    const char *s = d->pool + r->off, *e = s + r->len;
    bool brackets = r->field >= 0 && r->len >= 2 && *s == '[' && e[-1] == ']';   // <input type=submit>
    char tmp[1024];
    if (r->scale > 1) {
        size_t n = r->len < sizeof tmp - 1 ? r->len : sizeof tmp - 1;
        memcpy(tmp, s, n); tmp[n] = 0;
        cv_text(&cv, r->x, y, tmp, r->color, r->scale);
        if (r->flags & F_BOLD) cv_text(&cv, r->x + 1, y, tmp, r->color, r->scale);
    } else {
        int x = r->x;
        const char *first = s;
        while (s < e) {
            const char *at = s;
            uint32_t cp = utf8_next(&s);
            if (x > PAGE_W) break;
            if (brackets && (at == first || s == e)) cp = ' ';
            if (cp != ' ') glyph_style(x, y, cp, r->color, r->flags & (uint8_t)~F_CODE);
            x += 8;
        }
    }
    if (r->flags & F_ULINE) cv_fill(&cv, r->x, y + 14 * r->scale, r->w, r->scale, r->color);
    if (r->flags & F_STRIKE) cv_fill(&cv, r->x, y + 8 * r->scale, r->w, r->scale, r->color);
}

static void text_clip(int x, int y, const char *s, uint32_t color, int maxw);

static int run_h(const struct run *r) { return r->img >= 0 ? r->h : LINE * r->scale; }

// Kaynak resmi dw x dh'ye ölçekler (küçültürken blok ortalaması), saydamlığı beyaza karıştırır
static uint32_t *scale_image(const uint32_t *src, int sw, int sh, int dw, int dh) {
    uint32_t *d = malloc((size_t)dw * (size_t)dh * 4);
    if (!d) return NULL;
    for (int y = 0; y < dh; y++) {
        int y0 = (int)((int64_t)y * sh / dh), y1 = (int)((int64_t)(y + 1) * sh / dh);
        if (y1 <= y0) y1 = y0 + 1;
        for (int x = 0; x < dw; x++) {
            int x0 = (int)((int64_t)x * sw / dw), x1 = (int)((int64_t)(x + 1) * sw / dw);
            if (x1 <= x0) x1 = x0 + 1;
            uint32_t r = 0, g = 0, b = 0, a = 0, n = 0;
            for (int yy = y0; yy < y1; yy++)
                for (int xx = x0; xx < x1; xx++) {
                    uint32_t c = src[(size_t)yy * (size_t)sw + (size_t)xx], al = c >> 24;
                    r += (c >> 16 & 0xFF) * al; g += (c >> 8 & 0xFF) * al; b += (c & 0xFF) * al; a += al; n++;
                }
            uint32_t white = 255 * (255 * n - a), den = 255 * n;   // saydam kısım beyaz
            d[(size_t)y * (size_t)dw + (size_t)x] = (r + white) / den << 16 | (g + white) / den << 8 | (b + white) / den;
        }
    }
    return d;
}

static void draw_image(const struct doc *d, const struct run *r, int y) {
    struct image_ent *e = &d->imgs[r->img];
    if (e->state == IMG_DONE && (e->sw != r->w || e->sh != r->h)) {   // bu boyuta ilk çizim: ölçekle
        uint32_t *np = e->orig ? scale_image(e->orig, e->ow, e->oh, r->w, r->h)
                     : e->px ? scale_image(e->px, e->sw, e->sh, r->w, r->h) : NULL;
        if (np) {
            free(e->px);
            e->px = np; e->sw = r->w; e->sh = r->h;
            free(e->orig);                                      // ölçekli hâli yeter (bellek)
            e->orig = NULL;
        }
    }
    if (e->state == IMG_DONE && e->px && e->sw == r->w) {
        for (int row = 0; row < r->h; row++) {
            int sy = y + row;
            if (sy < TOP || sy >= H) continue;
            int x0 = r->x < 0 ? 0 : r->x, x1 = r->x + r->w > PAGE_W ? PAGE_W : r->x + r->w;
            if (x1 > x0) memcpy(cv.px + (size_t)sy * W + x0, e->px + (size_t)row * (size_t)r->w + (x0 - r->x), (size_t)(x1 - x0) * 4);
        }
        return;
    }
    // Yükleniyor / yüklenemedi: gri kutu, sığarsa açıklama
    cv_fill(&cv, r->x, y, r->w, r->h, C_RULE);
    if (r->w > 2 && r->h > 2) cv_fill(&cv, r->x + 1, y + 1, r->w - 2, r->h - 2, 0xF8F9FA);
    if (r->h >= 16 && r->w >= 24) {
        char tmp[200];
        size_t n = r->len < sizeof tmp - 1 ? r->len : sizeof tmp - 1;
        memcpy(tmp, d->pool + r->off, n); tmp[n] = 0;
        if (e->state != IMG_FAIL && r->w >= 40 && r->h >= 40) copy(tmp, "...", sizeof tmp);
        text_clip(r->x + 2, y + (r->h - 16) / 2, tmp, C_DIM, r->w - 4);
    }
}

static void draw_page(struct tab *t) {
    cv_fill(&cv, 0, TOP, W, VIEW_H, C_PAGE);
    const struct doc *d = &t->doc;
    int oy = t->scroll - TOP;                   // belge y -> ekran y: y - oy
    for (int i = 0; i < d->nrects; i++) {
        const struct rect *r = &d->rects[i];
        if (r->y + r->h < t->scroll || r->y > t->scroll + VIEW_H) continue;
        cv_fill(&cv, r->x, r->y - oy, r->w, r->h, r->color);
    }
    for (int i = 0; i < d->nruns; i++) {
        const struct run *r = &d->runs[i];
        if (r->y + run_h(r) < t->scroll || r->y > t->scroll + VIEW_H) continue;
        draw_run(d, r, oy, i);
    }
    // Kaydırma çubuğu
    cv_fill(&cv, W - SB_W, TOP, SB_W, VIEW_H, 0xF1F3F4);
    if (d->height > VIEW_H) {
        int th = VIEW_H * VIEW_H / d->height;
        if (th < 24) th = 24;
        int ty = TOP + (VIEW_H - th) * t->scroll / (d->height - VIEW_H);
        cv_fill(&cv, W - SB_W + 3, ty + 2, SB_W - 6, th - 4, 0xBDC1C6);
    }
}

// Basit simgeler (yazı tipinde ok yok): çizgilerle
static void icon_arrow(int cx, int cy, int dir, uint32_t c) {      // dir: -1 sol, 1 sağ
    cv_fill(&cv, cx - 7, cy - 1, 14, 2, c);
    int tip = cx + dir * 7;                                     // ok ucu: iki çapraz çizgi
    for (int i = 0; i < 6; i++) {
        cv_fill(&cv, tip - dir * i - (dir > 0 ? 1 : 0), cy - 1 - i, 2, 2, c);
        cv_fill(&cv, tip - dir * i - (dir > 0 ? 1 : 0), cy - 1 + i, 2, 2, c);
    }
}

static void icon_reload(int cx, int cy, uint32_t c) {
    for (int a = 0; a < 300; a += 6) {                         // 300 derecelik yay (sinüssüz: kare yaklaşık)
        static const int8_t cs[16][2] = { {7,0},{6,3},{5,5},{3,6},{0,7},{-3,6},{-5,5},{-6,3},{-7,0},{-6,-3},{-5,-5},{-3,-6},{0,-7},{3,-6},{5,-5},{6,-3} };
        int k = a * 16 / 360;
        cv_fill(&cv, cx + cs[k][0] - 1, cy + cs[k][1] - 1, 2, 2, c);
    }
    cv_fill(&cv, cx + 3, cy - 8, 5, 2, c);                     // ok ucu
    cv_fill(&cv, cx + 6, cy - 8, 2, 5, c);
}

static void text_clip(int x, int y, const char *s, uint32_t color, int maxw) {
    int maxc = maxw / 8;
    char tmp[256];
    size_t o = 0;
    int c = 0;
    for (const char *p = s; *p && o + 4 < sizeof tmp; ) {
        const char *q = p;
        utf8_next(&q);
        if (c == maxc - 1 && *q) { memcpy(tmp + o, "~", 1); o++; break; }
        memcpy(tmp + o, p, (size_t)(q - p));
        o += (size_t)(q - p);
        p = q;
        if (++c >= maxc) break;
    }
    tmp[o] = 0;
    cv_text(&cv, x, y, tmp, color, 1);
}

static int tab_w(void) { int w = (W - 60) / (ntabs ? ntabs : 1); return w > 220 ? 220 : w; }

#define OMNI_X 120
#define OMNI_W (W - OMNI_X - 16)

static void draw_chrome(void) {
    struct tab *t = tabs[cur_tab];
    // Sekme şeridi
    cv_fill(&cv, 0, 0, W, TAB_H, C_STRIP);
    int tw = tab_w();
    for (int i = 0; i < ntabs; i++) {
        int x = 8 + i * tw;
        bool on = i == cur_tab;
        cv_fill(&cv, x, 6, tw - 2, TAB_H - 6, on ? C_TAB : C_STRIP);
        if (on) { cv_fill(&cv, x + 1, 5, tw - 4, 1, C_TAB); }
        else if (i + 1 != cur_tab && i + 1 < ntabs) cv_fill(&cv, x + tw - 2, 12, 1, 16, 0xA0A4AA);
        const char *title = tabs[i]->title[0] ? tabs[i]->title : tabs[i]->url;
        cv_fill(&cv, x + 10, 16, 8, 8, tabs[i]->secure ? C_SECURE : C_LOGO);      // site simgesi yerine
        text_clip(x + 24, 12, title, on ? C_TEXT : C_DIM, tw - 52);
        cv_text(&cv, x + tw - 22, 12, "x", C_DIM, 1);
    }
    int px = 8 + ntabs * tw + 6;
    cv_text(&cv, px + 4, 11, "+", C_ICON, 1);
    // Araç çubuğu
    cv_fill(&cv, 0, TAB_H, W, BAR_H, C_BAR);
    cv_fill(&cv, 0, TOP - 1, W, 1, C_RULE);
    icon_arrow(BTN_BACK + 16, TAB_H + 22, -1, t->hpos > 0 ? C_ICON : C_ICON_OFF);
    icon_arrow(BTN_FWD + 16, TAB_H + 22, 1, t->hpos + 1 < t->nhist ? C_ICON : C_ICON_OFF);
    if (loading) {                                              // yüklenirken durdur (X)
        for (int i = -5; i <= 5; i++) {
            cv_fill(&cv, BTN_RELOAD + 16 + i, TAB_H + 22 + i, 2, 2, C_ICON);
            cv_fill(&cv, BTN_RELOAD + 16 + i, TAB_H + 22 - i, 2, 2, C_ICON);
        }
    } else icon_reload(BTN_RELOAD + 16, TAB_H + 22, C_ICON);
    // Adres çubuğu
    int oy = TAB_H + 7;
    cv_fill(&cv, OMNI_X, oy, OMNI_W, 30, editing ? C_FOCUS : C_OMNI);
    cv_fill(&cv, OMNI_X + 2, oy + 2, OMNI_W - 4, 26, editing ? C_OMNI_ON : C_OMNI);
    if (editing) {
        int x = OMNI_X + 14;
        if (select_all && edit_len) cv_fill(&cv, x - 1, oy + 6, chars(edit, edit_len) * 8 + 2, 18, 0xC6DAFC);
        text_clip(x, oy + 7, edit, C_TEXT, OMNI_W - 30);
        cv_fill(&cv, x + chars(edit, caret) * 8, oy + 6, 1, 18, C_TEXT);
    } else {
        int x = OMNI_X + 14;
        if (t->secure) { cv_fill(&cv, x, oy + 13, 8, 7, C_SECURE); cv_fill(&cv, x + 2, oy + 9, 4, 4, C_SECURE); cv_fill(&cv, x + 3, oy + 10, 2, 3, C_OMNI); x += 16; }
        const char *u = t->url;
        if (starts(u, "https://")) u += 8;
        else if (starts(u, "http://")) u += 7;
        char host[128];
        url_host(t->url, host, sizeof host);
        if (starts(t->url, "http")) {
            text_clip(x, oy + 7, host, C_TEXT, OMNI_W - 40);
            int hw = chars(host, strlen(host)) * 8;
            const char *rest = u + strlen(host);
            if (*rest && strcmp(rest, "/")) text_clip(x + hw, oy + 7, rest, C_DIM, OMNI_W - 40 - hw);
        } else text_clip(x, oy + 7, u, C_TEXT, OMNI_W - 40);
    }
}

static void draw(void) {
    if (win < 0) return;
    struct tab *t = tabs[cur_tab];
    draw_page(t);
    draw_chrome();
    if (finding) draw_findbar();
    if (status[0]) {
        int w = chars(status, strlen(status)) * 8 + 16;
        if (w > W - 20) w = W - 20;
        cv_fill(&cv, 0, H - STATUS_H, w, STATUS_H, 0xF1F3F4);
        cv_fill(&cv, 0, H - STATUS_H, w, 1, C_RULE);
        cv_fill(&cv, w - 1, H - STATUS_H, 1, STATUS_H, C_RULE);
        text_clip(8, H - STATUS_H + 3, status, C_DIM, w - 12);
    }
    win_draw(win, cv.px, W, H);
}

// ---- etkileşim ----------------------------------------------------------------------------------

static void scroll_to(struct tab *t, int y) {
    int max = t->doc.height - VIEW_H;
    if (max < 0) max = 0;
    t->scroll = y < 0 ? 0 : y > max ? max : y;
}

static void start_edit(void) {
    editing = true;
    select_all = true;
    copy(edit, tabs[cur_tab]->url, sizeof edit);
    edit_len = caret = strlen(edit);
}

static void go_back(struct tab *t, int dir) {
    int np = t->hpos + dir;
    if (np < 0 || np >= t->nhist) return;
    int old = t->hpos;
    t->hpos = np;
    char u[URL_MAX];
    copy(u, t->hist[np], sizeof u);
    if (!navigate(t, u, false)) t->hpos = old;
}

// Tek satırlık düzenleme (adres çubuğu, form kutusu, bul): Backspace, oklar, Home/End, yazı
static void line_edit(char *buf, size_t cap, size_t *caret, uint32_t k) {
    size_t len = strlen(buf), c = *caret;
    if (c > len) c = len;
    if (k == '\b') {
        if (!c) return;
        size_t p = c - 1;
        while (p && ((unsigned char)buf[p] & 0xC0) == 0x80) p--;
        memmove(buf + p, buf + c, len - c + 1);
        c = p;
    } else if (k == TUS_SOL) { while (c && ((unsigned char)buf[--c] & 0xC0) == 0x80) {} }
    else if (k == TUS_SAG) { if (c < len) { c++; while (c < len && ((unsigned char)buf[c] & 0xC0) == 0x80) c++; } }
    else if (k == TUS_BAS) c = 0;
    else if (k == TUS_SON) c = len;
    else if (k == TUS_SIL) {
        if (c < len) { size_t q = c + 1; while (q < len && ((unsigned char)buf[q] & 0xC0) == 0x80) q++; memmove(buf + c, buf + q, len - q + 1); }
    } else if (k >= 32 && k < 0xE000 && k != 127) {
        char u[4];
        int n = utf8_put(u, k);
        if (len + (size_t)n + 1 >= cap) return;
        memmove(buf + c + n, buf + c, len - c + 1);
        memcpy(buf + c, u, (size_t)n);
        c += (size_t)n;
    }
    *caret = c;
}

static void edit_key(uint32_t k) {
    if (k == '\n' || k == '\r') {
        char url[URL_MAX];
        omnibox_to_url(edit, url, sizeof url);
        navigate(tabs[cur_tab], url, true);
        return;
    }
    if (k == 27) { editing = false; return; }
    if (k == 1) { select_all = true; return; }                 // Ctrl+A
    if (select_all && (k == '\b' || k == TUS_SIL || (k >= 32 && k < 0xE000))) { edit[0] = 0; caret = 0; }
    select_all = false;
    line_edit(edit, sizeof edit, &caret, k);
    edit_len = strlen(edit);
}

// ---- formlar ----

static void form_encode(char *out, size_t n, size_t *o, const char *s) {
    static const char hx[] = "0123456789ABCDEF";
    for (; *s && *o + 4 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == ' ') out[(*o)++] = '+';
        else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~')
            out[(*o)++] = (char)c;
        else { out[(*o)++] = '%'; out[(*o)++] = hx[c >> 4]; out[(*o)++] = hx[c & 15]; }
    }
    out[*o] = 0;
}

// Formu GET ile gönderir (POST desteklenmiyor: çoğu arama formu GET'i de kabul eder)
static void submit(struct tab *t, int form, int by) {
    if (form < 0 || form >= t->doc.nforms) { snprintf(status, sizeof status, "Bu düğme betik (JavaScript) gerektiriyor"); return; }
    char url[URL_MAX * 2];
    copy(url, t->doc.forms[form].action, URL_MAX);
    char *q = strchr(url, '?'); if (q) *q = 0;
    char *h = strchr(url, '#'); if (h) *h = 0;
    size_t o = strlen(url);
    bool first = true;
    for (int i = 0; i < t->doc.nfields; i++) {
        const struct field *f = &t->doc.fields[i];
        if (f->form != form || !f->name[0] || (f->type == FLD_SUBMIT && i != by)) continue;
        if (o + 2 >= sizeof url) break;
        url[o++] = first ? '?' : '&';
        first = false;
        form_encode(url, sizeof url, &o, f->name);
        if (o + 2 < sizeof url) url[o++] = '=';
        form_encode(url, sizeof url, &o, f->value);
    }
    url[o < URL_MAX ? o : URL_MAX - 1] = 0;
    bool post = t->doc.forms[form].post;
    navigate(t, url, true);
    if (post) snprintf(status, sizeof status, "Not: form POST istiyordu, GET ile gönderildi");
}

static void field_key(uint32_t k) {
    struct tab *t = tabs[cur_tab];
    if (focus_field < 0 || focus_field >= t->doc.nfields) { focus_field = -1; return; }
    struct field *f = &t->doc.fields[focus_field];
    if (k == '\n' || k == '\r') {
        int by = -1;                                            // formun ilk gönder düğmesi (adı varsa gönderilir)
        for (int i = 0; i < t->doc.nfields; i++) if (t->doc.fields[i].form == f->form && t->doc.fields[i].type == FLD_SUBMIT) { by = i; break; }
        submit(t, f->form, by);
        return;
    }
    if (k == 27) { focus_field = -1; return; }
    line_edit(f->value, sizeof f->value, &fcaret, k);
}

// ---- sayfada bul ----

static uint32_t fold(uint32_t c) {
    if (c >= 'A' && c <= 'Z') return c + 32;
    // Chrome gibi aksan duyarsız: "kus" "Kuşu"yu da bulur
    switch (c) { case 0x130: case 0x131: return 'i'; case 0xC7: case 0xE7: return 'c'; case 0x11E: case 0x11F: return 'g';
                 case 0xD6: case 0xF6: return 'o'; case 0x15E: case 0x15F: return 's'; case 0xDC: case 0xFC: return 'u'; }
    return c;
}

static void find_update(struct tab *t, bool jump) {
    nmatches = 0;
    cur_match = -1;
    if (!find_text[0]) return;
    uint32_t nd[96]; int nn = 0;
    for (const char *p = find_text; *p && nn < 96; ) nd[nn++] = fold(utf8_next(&p));
    uint32_t *hay = malloc(sizeof(uint32_t) * 1024);
    if (!hay) return;
    for (int i = 0; i < t->doc.nruns; i++) {
        const struct run *r = &t->doc.runs[i];
        if ((r->field >= 0 && t->doc.fields[r->field].type == FLD_TEXT) || r->img >= 0) continue;
        const char *p = t->doc.pool + r->off, *e = p + r->len;
        int hn = 0;
        while (p < e && hn < 1024) hay[hn++] = fold(utf8_next(&p));
        for (int a = 0; a + nn <= hn; a++) {
            int k = 0;
            while (k < nn && hay[a + k] == nd[k]) k++;
            if (k < nn) continue;
            struct match *m = grow(matches, &cmatches, nmatches + 1, sizeof *m);
            if (!m) break;
            matches = m;
            matches[nmatches++] = (struct match){ i, a, nn };
            a += nn - 1;
        }
    }
    free(hay);
    if (!nmatches) return;
    // Ekrandaki ya da sonrasındaki ilk eşleşme
    cur_match = 0;
    for (int m = 0; m < nmatches; m++) if (t->doc.runs[matches[m].run].y >= t->scroll) { cur_match = m; break; }
    if (jump) {
        int y = t->doc.runs[matches[cur_match].run].y;
        if (y < t->scroll || y > t->scroll + VIEW_H - 40) scroll_to(t, y - VIEW_H / 3);
    }
}

static void find_step(struct tab *t, int dir) {
    if (!nmatches) return;
    cur_match = (cur_match + dir + nmatches) % nmatches;
    int y = t->doc.runs[matches[cur_match].run].y;
    if (y < t->scroll || y > t->scroll + VIEW_H - 40) scroll_to(t, y - VIEW_H / 3);
}

static void find_key(uint32_t k) {
    struct tab *t = tabs[cur_tab];
    if (k == 27) { finding = false; nmatches = 0; return; }
    if (k == '\n' || k == '\r' || k == TUS_ASAGI) { find_step(t, 1); return; }
    if (k == TUS_YUKARI) { find_step(t, -1); return; }
    line_edit(find_text, sizeof find_text, &find_len, k);
    find_update(t, true);
}

// Tab: sonraki yazı kutusuna odaklan (görünmüyorsa oraya kaydır)
static void next_field(struct tab *t, int dir) {
    int n = t->doc.nruns, start = -1;
    for (int i = 0; i < n; i++) if (t->doc.runs[i].field == focus_field && focus_field >= 0) { start = i; break; }
    for (int k = 1; k <= n; k++) {
        int i = ((start < 0 ? (dir > 0 ? -1 : 0) : start) + dir * k + n * 2) % n;
        const struct run *r = &t->doc.runs[i];
        if (r->field < 0 || t->doc.fields[r->field].type != FLD_TEXT) continue;
        focus_field = r->field;
        fcaret = strlen(t->doc.fields[r->field].value);
        editing = false;
        if (r->y < t->scroll || r->y > t->scroll + VIEW_H - 40) scroll_to(t, r->y - VIEW_H / 3);
        return;
    }
}

static void draw_findbar(void) {
    int w = 380, x = W - w - 24, y = TOP + 6;
    cv_fill(&cv, x - 1, y - 1, w + 2, 38, 0xC4C7CC);
    cv_fill(&cv, x, y, w, 36, 0xFFFFFF);
    char cnt[24];
    snprintf(cnt, sizeof cnt, "%d/%d", nmatches ? cur_match + 1 : 0, nmatches);
    int cw = (int)strlen(cnt) * 8;
    text_clip(x + 12, y + 10, find_text[0] ? find_text : "Sayfada bul", find_text[0] ? C_TEXT : 0x9AA0A6, w - cw - 40);
    if (find_text[0]) cv_fill(&cv, x + 12 + chars(find_text, find_len) * 8, y + 9, 1, 18, C_TEXT);
    cv_text(&cv, x + w - cw - 12, y + 10, cnt, find_text[0] && !nmatches ? 0xD93025 : C_DIM, 1);
}

static void click(int x, int y) {
    struct tab *t = tabs[cur_tab];
    if (y < TAB_H) {
        int tw = tab_w();
        int i = (x - 8) / tw;
        if (x >= 8 && i < ntabs) {
            if (x > 8 + i * tw + tw - 28) {                     // x: kapat
                if (ntabs == 1) { close_tab(0); new_tab("boru:yeni"); }
                else close_tab(i);
            } else cur_tab = i;
            editing = false;
        } else if (x >= 8 + ntabs * tw && x < 8 + ntabs * tw + 30) new_tab("boru:yeni");
        return;
    }
    if (y < TOP) {
        if (x >= BTN_BACK && x < BTN_BACK + 32) go_back(t, -1);
        else if (x >= BTN_FWD && x < BTN_FWD + 32) go_back(t, 1);
        else if (x >= BTN_RELOAD && x < BTN_RELOAD + 32) { char u[URL_MAX]; copy(u, t->url, sizeof u); navigate(t, u, false); }
        else if (x >= OMNI_X && x < OMNI_X + OMNI_W) {
            if (!editing) start_edit();
            else { select_all = false; int c = (x - OMNI_X - 14) / 8; size_t p = 0; while (c-- > 0 && p < edit_len) { p++; while (p < edit_len && ((unsigned char)edit[p] & 0xC0) == 0x80) p++; } caret = p; }
        }
        return;
    }
    editing = false;
    focus_field = -1;
    if (x >= W - SB_W) {                                       // kaydırma çubuğu
        if (t->doc.height > VIEW_H) {
            sb_drag = y;
            scroll_to(t, (y - TOP) * (t->doc.height - VIEW_H) / VIEW_H);
        }
        return;
    }
    int dy = y - TOP + t->scroll;
    for (int i = 0; i < t->doc.nruns; i++) {
        const struct run *r = &t->doc.runs[i];
        if (r->field >= 0 && dy >= r->y - 3 && dy < r->y + LINE + 2 && x >= r->x - 6 && x < r->x + r->w + 6) {
            const struct field *f = &t->doc.fields[r->field];
            if (f->type == FLD_TEXT) {
                focus_field = r->field;
                size_t vl = strlen(f->value), p = 0;
                int c = (x - r->x - 4 + 4) / 8;
                while (c-- > 0 && p < vl) { p++; while (p < vl && ((unsigned char)f->value[p] & 0xC0) == 0x80) p++; }
                fcaret = p;
            } else submit(t, f->form, r->field);
            return;
        }
        if (r->link >= 0 && dy >= r->y && dy < r->y + run_h(r) && x >= r->x && x < r->x + r->w) {
            char u[URL_MAX];
            copy(u, t->doc.links[r->link], sizeof u);
            if (starts(u, "mailto:")) { snprintf(status, sizeof status, "E-posta bağlantısı: %s", u + 7); return; }
            char *hash = strchr(u, '#');
            char cur[URL_MAX];
            copy(cur, t->url, sizeof cur);
            char *ch = strchr(cur, '#'); if (ch) *ch = 0;
            if (hash) {                                         // aynı sayfada bir yere
                *hash = 0;
                bool same = !strcmp(u, cur);
                *hash = '#';
                if (same) { if (!go_anchor(t, u)) scroll_to(t, 0); return; }
            }
            navigate(t, u, true);
            return;
        }
    }
}

static void page_key(uint32_t k) {
    struct tab *t = tabs[cur_tab];
    int page = VIEW_H - 40;
    if (k == TUS_ASAGI) scroll_to(t, t->scroll + 40);
    else if (k == TUS_YUKARI) scroll_to(t, t->scroll - 40);
    else if (k == TUS_SAYFA_ASAGI || k == ' ') scroll_to(t, t->scroll + page);
    else if (k == TUS_SAYFA_YUKARI) scroll_to(t, t->scroll - page);
    else if (k == TUS_BAS) scroll_to(t, 0);
    else if (k == TUS_SON) scroll_to(t, t->doc.height);
    else if (k == '\b') go_back(t, -1);
}

// ---- metin çıktısı (boru -m) --------------------------------------------------------------------------

static int dump(const char *url) {
    struct doc d = { 0 };
    char final[URL_MAX];
    fetch(url, &d, final, sizeof final, 80 * 8 + 2 * MARGIN);
    printf("Adres: %s\nBaşlık: %s\n\n", final, d.title);
    // Satırlar: runs y'ye göre sıralı eklenir (aynı satırdakiler x'e göre)
    int i = 0;
    while (i < d.nruns) {
        int y = d.runs[i].y;
        char line[1024];
        int col = 0;
        size_t o = 0;
        int j = i;
        while (j < d.nruns && d.runs[j].y == y) j++;
        // aynı satırdakileri x'e göre sırala (ekleme)
        for (int a = i + 1; a < j; a++) {
            struct run r = d.runs[a]; int b = a;
            while (b > i && d.runs[b - 1].x > r.x) { d.runs[b] = d.runs[b - 1]; b--; }
            d.runs[b] = r;
        }
        for (int k = i; k < j; k++) {
            const struct run *r = &d.runs[k];
            int want = (r->x - MARGIN) / 8;
            while (col < want && o + 1 < sizeof line) { line[o++] = ' '; col++; }
            size_t n = r->len < sizeof line - o - 16 ? r->len : sizeof line - o - 16;
            memcpy(line + o, d.pool + r->off, n);
            o += n;
            col += chars(d.pool + r->off, n);
            if (r->link >= 0) o += (size_t)snprintf(line + o, sizeof line - o, "[%d]", r->link + 1);
        }
        line[o] = 0;
        printf("%s\n", line);
        i = j;
    }
    if (d.nlinks) {
        printf("\nBağlantılar:\n");
        for (int k = 0; k < d.nlinks; k++) printf("[%d] %s\n", k + 1, d.links[k]);
    }
    for (int f = 0; f < d.nforms; f++) {
        printf("%sForm %d: %s %s\n", f ? "" : "\nFormlar:\n", f + 1, d.forms[f].post ? "POST" : "GET", d.forms[f].action);
        for (int k = 0; k < d.nfields; k++) {
            const struct field *x = &d.fields[k];
            if (x->form != f) continue;
            printf("   %s %s=%s\n", x->type == FLD_TEXT ? "kutu" : x->type == FLD_HIDDEN ? "gizli" : "düğme", x->name, x->value);
        }
    }
    doc_free(&d);
    return 0;
}

// ---- seçim ve pano --------------------------------------------------------------------------------------

static bool press_page, selecting, has_sel;
static int press_x, press_y;
static int sel_a, sel_ac, sel_b, sel_bc;        // seçim uçları: (run, karakter)

// Ekran noktasındaki (run, karakter): aynı satırda en yakın run; satır yoksa önceki satırın sonu
static void hit(struct tab *t, int x, int y, int *run, int *ch) {
    const struct doc *d = &t->doc;
    int dy = y - TOP + t->scroll, best = -1, bd = 1 << 30, last_before = -1;
    for (int i = 0; i < d->nruns; i++) {
        const struct run *r = &d->runs[i];
        if (r->y <= dy) last_before = i;
        if (dy < r->y || dy >= r->y + run_h(r)) continue;
        int dist = x < r->x ? r->x - x : x >= r->x + r->w ? x - (r->x + r->w) + 1 : 0;
        if (dist < bd) { bd = dist; best = i; }
    }
    if (best < 0) { *run = last_before < 0 ? 0 : last_before; *ch = last_before < 0 ? 0 : 1 << 20; return; }
    const struct run *r = &d->runs[best];
    int cw = 8 * r->scale, n = chars(d->pool + r->off, r->len);
    int c = r->img >= 0 ? (x < r->x + r->w / 2 ? 0 : n) : (x - r->x + cw / 2) / cw;
    *run = best;
    *ch = c < 0 ? 0 : c > n ? n : c;
}

// Seçimin bu run'daki karakter aralığı [s, e); seçili değilse false
static bool sel_range_in(int i, int n, int *s, int *e) {
    if (!has_sel) return false;
    int ar = sel_a, ac = sel_ac, br = sel_b, bc = sel_bc;
    if (br < ar || (br == ar && bc < ac)) { int tr = ar, tc = ac; ar = br; ac = bc; br = tr; bc = tc; }
    if (i < ar || i > br) return false;
    *s = i == ar ? ac : 0;
    *e = i == br ? bc : n;
    if (*e > n) *e = n;
    if (*s > n) *s = n;
    return *e > *s;
}

// Seçili metin: run'lar sırayla; satır değişince \n, aradaki boşlukta ' '
static char *selected_text(struct tab *t, size_t *len) {
    const struct doc *d = &t->doc;
    size_t cap = 1024, o = 0;
    char *b = malloc(cap);
    int prev = -1;
    for (int i = 0; b && i < d->nruns; i++) {
        const struct run *r = &d->runs[i];
        if (r->img >= 0) continue;
        int n = chars(d->pool + r->off, r->len), s, e;
        if (!sel_range_in(i, n, &s, &e)) continue;
        const char *p = d->pool + r->off, *end = p + r->len;
        for (int k = 0; k < s && p < end; k++) utf8_next(&p);
        const char *q = p;
        for (int k = s; k < e && q < end; k++) utf8_next(&q);
        size_t need = (size_t)(q - p) + 2;
        if (o + need + 1 > cap) { while (o + need + 1 > cap) cap *= 2; char *nb = realloc(b, cap); if (!nb) break; b = nb; }
        if (prev >= 0) {
            const struct run *pr = &d->runs[prev];
            if (r->y >= pr->y + run_h(pr)) b[o++] = '\n';
            else if (r->x > pr->x + pr->w) b[o++] = ' ';
        }
        memcpy(b + o, p, (size_t)(q - p));
        o += (size_t)(q - p);
        prev = i;
    }
    if (b) b[o] = 0;
    *len = o;
    return b;
}

static void copy_key(struct tab *t) {
    const char *what = NULL;
    if (editing) { clip_set(edit, strlen(edit)); what = "Adres"; }
    else if (focus_field >= 0 && focus_field < t->doc.nfields) { const char *v = t->doc.fields[focus_field].value; clip_set(v, strlen(v)); what = "Kutudaki yazı"; }
    else if (finding) { clip_set(find_text, strlen(find_text)); what = "Aranan"; }
    else if (has_sel) {
        size_t n;
        char *b = selected_text(t, &n);
        if (b) { clip_set(b, n); free(b); }
        snprintf(status, sizeof status, "Kopyalandı (%lu bayt)", (unsigned long)n);
        return;
    } else { clip_set(t->url, strlen(t->url)); what = "Sayfa adresi"; }
    snprintf(status, sizeof status, "%s kopyalandı", what);
}

static void paste_key(void) {
    struct tab *t = tabs[cur_tab];
    size_t n;
    char *c = clip_get(&n);
    if (!c) return;
    char *buf; size_t cap, *caret_p;
    if (editing) {
        if (select_all) { edit[0] = 0; caret = 0; select_all = false; }
        buf = edit; cap = sizeof edit; caret_p = &caret;
    } else if (focus_field >= 0 && focus_field < t->doc.nfields) {
        buf = t->doc.fields[focus_field].value; cap = sizeof t->doc.fields[0].value; caret_p = &fcaret;
    } else if (finding) {
        buf = find_text; cap = sizeof find_text; caret_p = &find_len;
    } else {                                                        // sayfada: adres çubuğuna yapıştır (Chrome gibi)
        start_edit();
        edit[0] = 0; caret = 0; select_all = false;
        buf = edit; cap = sizeof edit; caret_p = &caret;
    }
    for (const char *p = c; *p; ) {
        uint32_t cp = utf8_next(&p);
        if (cp == '\r') continue;
        if (cp == '\n' || cp == '\t') cp = ' ';
        line_edit(buf, cap, caret_p, cp);
    }
    free(c);
    edit_len = strlen(edit);
    if (finding) find_update(t, true);
}

// ---- resim yükleme (arka planda, görünen ve yakınındakiler önce) ----------------------------------------

static struct win_event pend[32];   // resim inerken gelen ve kaydırma olmayan olaylar: indirme kesilir, sonra işlenir
static int npend;

static bool img_progress(long got) {
    (void)got;
    struct tab *t = tabs[cur_tab];
    struct win_event ev;
    bool moved = false;
    while (win_event(win, &ev, 0)) {
        if (ev.type == EV_CLOSE) exit(0);
        bool scroll_key = ev.type == EV_KEY && (ev.a == TUS_ASAGI || ev.a == TUS_YUKARI || ev.a == TUS_SAYFA_ASAGI
                          || ev.a == TUS_SAYFA_YUKARI) && !editing && focus_field < 0 && !finding;
        if (ev.type == EV_WHEEL) scroll_to(t, t->scroll + ev.c * 3 * LINE);
        else if (scroll_key) {
            int d = ev.a == TUS_ASAGI ? 40 : ev.a == TUS_YUKARI ? -40 : ev.a == TUS_SAYFA_ASAGI ? VIEW_H - 40 : 40 - VIEW_H;
            scroll_to(t, t->scroll + d);
        } else {
            if (npend < 32) pend[npend++] = ev;
            return false;
        }
        moved = true;
    }
    if (moved) draw();
    return true;
}

// Boyutu bilinmeyen resimler gelince sayfa yeniden dizilir (resim girdileri ve kaynak korunur)
static void relayout(struct tab *t) {
    struct doc nd = { 0 };
    nd.imgs = t->doc.imgs; nd.nimgs = t->doc.nimgs; nd.cimgs = t->doc.cimgs;
    nd.src = t->doc.src; nd.srclen = t->doc.srclen;
    t->doc.imgs = NULL; t->doc.nimgs = t->doc.cimgs = 0; t->doc.src = NULL;
    for (int i = 0; i < nd.nimgs; i++) nd.imgs[i].alt_sized = false;
    char base[URL_MAX];
    copy(base, t->doc.base, sizeof base);
    copy(nd.base, base, sizeof nd.base);
    layout(&nd, nd.src, nd.srclen, base, PAGE_W, t->doc.plain);
    doc_free(&t->doc);
    t->doc = nd;
    focus_field = -1;
    scroll_to(t, t->scroll);
    if (finding) find_update(t, false);
}

// Sıradaki resmi yükler; true: bir şey değişti (çizilmeli)
static bool load_next_image(struct tab *t) {
    struct doc *d = &t->doc;
    int best = -1, best_dist = 1 << 30;
    for (int i = 0; i < d->nruns; i++) {
        const struct run *r = &d->runs[i];
        if (r->img < 0 || d->imgs[r->img].state != IMG_WAIT) continue;
        int top = r->y, bot = r->y + r->h, dist;
        if (bot >= t->scroll && top <= t->scroll + VIEW_H) dist = 0;           // görünüyor
        else if (top > t->scroll + VIEW_H) dist = top - (t->scroll + VIEW_H);  // aşağıda
        else dist = t->scroll - bot + VIEW_H / 2;                              // yukarıda (sonra)
        if (dist < best_dist && dist < 2 * VIEW_H) { best_dist = dist; best = r->img; }
    }
    if (best < 0) return false;
    struct image_ent *e = &d->imgs[best];
    char cur[URL_MAX];
    copy(cur, e->url, sizeof cur);
    struct http_response r;
    bool got = false;
    net_progress = img_progress;
    for (int hop = 0; hop < 4; hop++) {
        char req[URL_MAX * 3];
        url_for_request(cur, req, sizeof req);
        if (http_get(req, &r, false) < 0) break;
        char loc[URL_MAX];
        if (r.status >= 300 && r.status < 400 && header(r.raw, r.body, "location", loc, sizeof loc)) {
            char next[URL_MAX];
            resolve(cur, loc, next, sizeof next);
            copy(cur, next, sizeof cur);
            http_free(&r);
            continue;
        }
        got = true;
        break;
    }
    net_progress = NULL;
    if (npend) { if (got) http_free(&r); return false; }      // kullanıcı bir şey yaptı: sonra yeniden denenir
    struct anka_image im;
    if (!got || r.status >= 400 || !image_decode((const uint8_t *)r.body, r.len, &im, 2048u * 2048u)) {
        if (got) http_free(&r);
        e->state = IMG_FAIL;
        return true;
    }
    http_free(&r);
    if (im.w > 1200) {                                          // büyük resim: sayfa genişliğine indir (bellek)
        int nw = 1200, nh = im.h * 1200 / im.w;
        if (nh < 1) nh = 1;
        uint32_t *sp = scale_image(im.px, im.w, im.h, nw, nh);
        if (sp) {
            free(im.px);
            for (size_t i = 0; i < (size_t)nw * (size_t)nh; i++) sp[i] |= 0xFF000000u;   // artık opak
            im.px = sp; im.w = nw; im.h = nh;
        }
    }
    e->orig = im.px; e->ow = im.w; e->oh = im.h;
    e->state = IMG_DONE;
    if (e->alt_sized) relayout(t);
    return true;
}

static bool images_waiting(struct tab *t) {
    for (int i = 0; i < t->doc.nruns; i++) {
        const struct run *r = &t->doc.runs[i];
        if (r->img >= 0 && t->doc.imgs[r->img].state == IMG_WAIT && r->y < t->scroll + 3 * VIEW_H && r->y + r->h > t->scroll - 2 * VIEW_H)
            return true;
    }
    return false;
}

int main(int argc, char **argv) {
    http_user_agent = "Boru/0.1 (AnkaOS; x86_64)";     // kendini olduğu gibi tanıtır
    if (argc > 2 && !strcmp(argv[1], "-m")) {
        char url[URL_MAX];
        omnibox_to_url(argv[2], url, sizeof url);
        return dump(url);
    }
    win = win_create(W, H, "Börü");
    if (win < 0 || !cv_init(&cv, W, H)) { eprintf("Pencere açılamadı\n"); return 1; }
    char first[URL_MAX];
    if (argc > 1) omnibox_to_url(argv[1], first, sizeof first);
    else copy(first, "boru:yeni", sizeof first);
    if (!new_tab(first)) return 1;
    if (argc <= 1) start_edit();
    draw();
    for (;;) {
        struct win_event ev;
        if (npend) { ev = pend[0]; memmove(pend, pend + 1, (size_t)(--npend) * sizeof *pend); }
        else if (!win_event(win, &ev, images_waiting(tabs[cur_tab]) ? 0 : 1000)) {
            if (images_waiting(tabs[cur_tab]) && load_next_image(tabs[cur_tab])) draw();
            continue;
        }
        if (ev.type == EV_CLOSE) return 0;
        struct tab *t = tabs[cur_tab];
        int before = cur_tab, before_n = ntabs;
        if (ev.type == EV_DOWN) {
            if (!(ev.c & 1)) continue;
            if (ev.b >= TOP && ev.a < W - SB_W) {                    // sayfa: bırakınca tıklama, sürüklenirse seçim
                press_page = true; press_x = ev.a; press_y = ev.b; selecting = false;
                hit(t, ev.a, ev.b, &sel_a, &sel_ac);
                sel_b = sel_a; sel_bc = sel_ac;
                has_sel = false;
                editing = false;
            } else click(ev.a, ev.b);
        }
        else if (ev.type == EV_WHEEL) scroll_to(t, t->scroll + ev.c * 3 * LINE);
        else if (ev.type == EV_MOVE && sb_drag >= 0) {
            if (t->doc.height > VIEW_H) scroll_to(t, (ev.b - TOP) * (t->doc.height - VIEW_H) / VIEW_H);
        } else if (ev.type == EV_MOVE && press_page) {
            int dx = ev.a - press_x, dy = ev.b - press_y;
            if (dx * dx + dy * dy > 16) selecting = true;
            if (!selecting) continue;
            if (ev.b > H - 24) scroll_to(t, t->scroll + 24);           // kenara sürükleyince kaydır
            else if (ev.b < TOP + 8) scroll_to(t, t->scroll - 24);
            hit(t, ev.a, ev.b, &sel_b, &sel_bc);
            has_sel = sel_a != sel_b || sel_ac != sel_bc;
        } else if (ev.type == EV_UP) {
            sb_drag = -1;
            if (press_page && !selecting) click(press_x, press_y);
            press_page = false;
            selecting = false;
        }
        else if (ev.type == EV_KEY) {
            uint32_t k = (uint32_t)ev.a;
            status[0] = 0;
            if (k == 3) copy_key(t);                                       // Ctrl+C
            else if (k == 0x16) paste_key();                               // Ctrl+V
            else if (k == 1 && !editing && focus_field < 0 && !finding && t->doc.nruns) {   // Ctrl+A: sayfanın tümü
                sel_a = 0; sel_ac = 0; sel_b = t->doc.nruns - 1; sel_bc = 1 << 20; has_sel = true;
            }
            else if (k == 0x0C) { finding = false; start_edit(); }          // Ctrl+L
            else if (k == 0x06) { finding = true; editing = false; focus_field = -1; find_len = strlen(find_text); find_update(t, true); }  // Ctrl+F
            else if (k == 0x14) { if (new_tab("boru:yeni")) start_edit(); } // Ctrl+T
            else if (k == 0x17) {                                          // Ctrl+W
                if (ntabs == 1) return 0;
                close_tab(cur_tab);
                editing = false;
            }
            else if (k == 0x12) { char u[URL_MAX]; copy(u, t->url, sizeof u); navigate(t, u, false); }   // Ctrl+R
            else if (k == TUS_CTRL_TAB) { cur_tab = (cur_tab + 1) % ntabs; editing = false; }
            else if ((k == '\t' || k == TUS_SHIFT_TAB) && !finding) next_field(t, k == '\t' ? 1 : -1);
            else if (finding) find_key(k);
            else if (focus_field >= 0) field_key(k);
            else if (editing) edit_key(k);
            else page_key(k);
        } else continue;
        if (cur_tab != before || ntabs != before_n) {               // başka sekme: form odağı ve bulunanlar onun değil
            focus_field = -1;
            has_sel = false;
            if (finding) find_update(tabs[cur_tab], false);
        }
        draw();
    }
}
