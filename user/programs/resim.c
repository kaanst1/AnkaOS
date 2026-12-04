// Resim: resim görüntüleyici. PNG (8 bit gri/RGB/RGBA/paletli, 1-8 bit palet, taramasız),
// BMP (24/32 bit sıkıştırmasız) ve PPM (P6).
//   resim dosya            pencerede göster
//   resim -b dosya         pencere açmadan bilgi: boyut, biçim, piksel özeti (testler için)
// Tuşlar: + / - yakınlaştır, 0 sığdır, 1 gerçek boyut, oklar kaydır (büyütülmüşken),
//         Sayfa Aşağı / Yukarı: klasördeki sonraki / önceki resim, Esc çık.
#include "anka.h"

#define MAX_FILE (24u << 20)
#define MAX_PIXELS (4096u * 4096u)
#define WIN_MAX_W 960
#define WIN_MAX_H 640
#define BAR 22

struct image { int w, h; uint32_t *px; const char *fmt; };
static char err[96];

static bool fail(const char *m) { snprintf(err, sizeof err, "%s", m); return false; }

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0]; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

// Saydam pikseller koyu dama tahtası üzerine karıştırılır
static uint32_t blend(int x, int y, uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
    uint32_t bg = ((x >> 3) + (y >> 3)) & 1 ? 0x3A3D5C : 0x2B2D42;
    uint32_t br = bg >> 16 & 0xFF, bgc = bg >> 8 & 0xFF, bb = bg & 0xFF;
    r = (r * a + br * (255 - a)) / 255;
    g = (g * a + bgc * (255 - a)) / 255;
    b = (b * a + bb * (255 - a)) / 255;
    return r << 16 | g << 8 | b;
}

static bool alloc_image(struct image *im, uint32_t w, uint32_t h) {
    if (!w || !h || w > 16384 || h > 16384 || (uint64_t)w * h > MAX_PIXELS) return fail("resim çok büyük ya da boyutu geçersiz");
    im->w = (int)w;
    im->h = (int)h;
    im->px = malloc((size_t)w * h * 4);
    return im->px ? true : fail("bellek yetersiz");
}

// ---- inflate (RFC 1951) ------------------------------------------------------------

struct bits { const uint8_t *p, *end; uint32_t buf; int n; bool bad; };

static uint32_t getbits(struct bits *b, int n) {
    while (b->n < n) {
        if (b->p >= b->end) { b->bad = true; return 0; }
        b->buf |= (uint32_t)*b->p++ << b->n;
        b->n += 8;
    }
    uint32_t v = b->buf & ((1u << n) - 1);
    b->buf >>= n;
    b->n -= n;
    return v;
}

struct huff { uint16_t count[16], sym[288]; };

static bool build(struct huff *h, const uint8_t *len, int n) {
    uint16_t offs[16];
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++) h->count[len[i]]++;
    h->count[0] = 0;
    int left = 1;
    for (int i = 1; i < 16; i++) { left <<= 1; left -= h->count[i]; if (left < 0) return false; }
    offs[1] = 0;
    for (int i = 1; i < 15; i++) offs[i + 1] = (uint16_t)(offs[i] + h->count[i]);
    for (int i = 0; i < n; i++) if (len[i]) h->sym[offs[len[i]]++] = (uint16_t)i;
    return true;
}

static int decode_sym(struct bits *b, const struct huff *h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
        code |= (int)getbits(b, 1);
        int count = h->count[len];
        if (code - count < first) return h->sym[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
        if (b->bad) return -1;
    }
    return -1;
}

static const uint16_t len_base[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const uint8_t len_extra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const uint16_t dist_base[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const uint8_t dist_extra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

// out: en fazla cap bayt; yazılan bayt sayısı ya da -1
static long inflate(const uint8_t *in, size_t inlen, uint8_t *out, size_t cap) {
    struct bits b = { in, in + inlen, 0, 0, false };
    size_t o = 0;
    static struct huff lit, dist;
    bool last;
    do {
        last = getbits(&b, 1);
        uint32_t type = getbits(&b, 2);
        if (type == 0) {                                    // saklanmış blok
            b.buf = 0; b.n = 0;                             // bayt sınırına hizala
            if (b.end - b.p < 4) return -1;
            uint16_t len = le16(b.p), nlen = le16(b.p + 2);
            b.p += 4;
            if ((uint16_t)~nlen != len || b.end - b.p < len || o + len > cap) return -1;
            memcpy(out + o, b.p, len);
            b.p += len;
            o += len;
            continue;
        }
        uint8_t lens[320];
        if (type == 1) {                                    // sabit Huffman
            int i = 0;
            for (; i < 144; i++) lens[i] = 8;
            for (; i < 256; i++) lens[i] = 9;
            for (; i < 280; i++) lens[i] = 7;
            for (; i < 288; i++) lens[i] = 8;
            build(&lit, lens, 288);
            for (i = 0; i < 30; i++) lens[i] = 5;
            build(&dist, lens, 30);
        } else if (type == 2) {                             // dinamik Huffman
            int hlit = (int)getbits(&b, 5) + 257, hdist = (int)getbits(&b, 5) + 1, hclen = (int)getbits(&b, 4) + 4;
            static const uint8_t ord[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
            uint8_t cl[19] = { 0 };
            for (int i = 0; i < hclen; i++) cl[ord[i]] = (uint8_t)getbits(&b, 3);
            struct huff clh;
            if (!build(&clh, cl, 19)) return -1;
            int n = 0;
            while (n < hlit + hdist) {
                int sym = decode_sym(&b, &clh);
                if (sym < 0) return -1;
                if (sym < 16) { lens[n++] = (uint8_t)sym; continue; }
                int rep, val = 0;
                if (sym == 16) { if (!n) return -1; val = lens[n - 1]; rep = 3 + (int)getbits(&b, 2); }
                else if (sym == 17) rep = 3 + (int)getbits(&b, 3);
                else rep = 11 + (int)getbits(&b, 7);
                if (n + rep > hlit + hdist) return -1;
                while (rep--) lens[n++] = (uint8_t)val;
            }
            if (!build(&lit, lens, hlit) || !build(&dist, lens + hlit, hdist)) return -1;
        } else {
            return -1;
        }
        for (;;) {
            int sym = decode_sym(&b, &lit);
            if (sym < 0 || b.bad) return -1;
            if (sym < 256) { if (o >= cap) return -1; out[o++] = (uint8_t)sym; continue; }
            if (sym == 256) break;
            sym -= 257;
            if (sym >= 29) return -1;
            size_t len = len_base[sym] + getbits(&b, len_extra[sym]);
            int ds = decode_sym(&b, &dist);
            if (ds < 0 || ds >= 30) return -1;
            size_t d = dist_base[ds] + getbits(&b, dist_extra[ds]);
            if (d > o || o + len > cap) return -1;
            for (size_t i = 0; i < len; i++, o++) out[o] = out[o - d];
        }
    } while (!last && !b.bad);
    return b.bad ? -1 : (long)o;
}

// ---- PNG --------------------------------------------------------------------------

static int paeth(int a, int b, int c) {
    int p = a + b - c, pa = p > a ? p - a : a - p, pb = p > b ? p - b : b - p, pc = p > c ? p - c : c - p;
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

static bool load_png(const uint8_t *d, size_t n, struct image *im) {
    im->fmt = "PNG";
    if (n < 33 || memcmp(d, "\x89PNG\r\n\x1a\n", 8)) return fail("PNG imzası yok");
    uint32_t w = 0, h = 0;
    int depth = 0, ctype = 0, interlace = 0;
    uint8_t pal[256 * 4];
    int npal = 0;
    for (int i = 0; i < 256; i++) { pal[i * 4 + 3] = 255; }
    uint8_t *z = NULL;
    size_t zlen = 0, zcap = 0;
    size_t p = 8;
    bool ended = false;
    while (p + 12 <= n && !ended) {
        uint32_t len = be32(d + p);
        const uint8_t *type = d + p + 4, *body = d + p + 8;
        if (len > n - p - 12) { free(z); return fail("PNG bozuk (parça taşıyor)"); }
        if (!memcmp(type, "IHDR", 4) && len >= 13) {
            w = be32(body); h = be32(body + 4);
            depth = body[8]; ctype = body[9]; interlace = body[12];
        } else if (!memcmp(type, "PLTE", 4)) {
            npal = (int)len / 3;
            if (npal > 256) npal = 256;
            for (int i = 0; i < npal; i++) { pal[i * 4] = body[i * 3]; pal[i * 4 + 1] = body[i * 3 + 1]; pal[i * 4 + 2] = body[i * 3 + 2]; }
        } else if (!memcmp(type, "tRNS", 4) && ctype == 3) {
            for (uint32_t i = 0; i < len && i < 256; i++) pal[i * 4 + 3] = body[i];
        } else if (!memcmp(type, "IDAT", 4)) {
            if (zlen + len > zcap) {
                zcap = (zlen + len) * 2;
                uint8_t *nz = realloc(z, zcap);
                if (!nz) { free(z); return fail("bellek yetersiz"); }
                z = nz;
            }
            memcpy(z + zlen, body, len);
            zlen += len;
        } else if (!memcmp(type, "IEND", 4)) {
            ended = true;
        }
        p += 12 + len;
    }
    if (!w || !z) { free(z); return fail("PNG'de resim verisi yok"); }
    if (interlace) { free(z); return fail("taramalı (interlaced) PNG desteklenmiyor"); }
    int channels;
    switch (ctype) {
    case 0: channels = 1; break;
    case 2: channels = 3; break;
    case 3: channels = 1; break;
    case 4: channels = 2; break;
    case 6: channels = 4; break;
    default: free(z); return fail("bilinmeyen PNG renk türü");
    }
    if (depth != 8 && !(ctype == 3 && (depth == 1 || depth == 2 || depth == 4)) && !(ctype == 0 && depth < 8 && depth > 0))
        { free(z); return fail("bu PNG bit derinliği desteklenmiyor (8 bit ya da paletli olmalı)"); }
    if (!alloc_image(im, w, h)) { free(z); return false; }
    size_t stride = ((size_t)w * channels * depth + 7) / 8;
    size_t raw_len = (stride + 1) * h;
    uint8_t *raw = malloc(raw_len);
    if (!raw) { free(z); return fail("bellek yetersiz"); }
    if (zlen < 6 || (z[0] & 0x0F) != 8) { free(z); free(raw); return fail("PNG sıkıştırması zlib değil"); }
    long got = inflate(z + 2, zlen - 2, raw, raw_len);
    free(z);
    if (got != (long)raw_len) { free(raw); return fail("PNG verisi açılamadı (bozuk ya da eksik)"); }
    // Satır filtreleri (yerinde)
    int bpp = (channels * depth + 7) / 8;
    uint8_t *prev = NULL;
    for (uint32_t y = 0; y < h; y++) {
        uint8_t *row = raw + y * (stride + 1), f = row[0], *c = row + 1;
        for (size_t i = 0; i < stride; i++) {
            int a = i >= (size_t)bpp ? c[i - bpp] : 0, b = prev ? prev[i] : 0, cc = prev && i >= (size_t)bpp ? prev[i - bpp] : 0;
            switch (f) {
            case 1: c[i] = (uint8_t)(c[i] + a); break;
            case 2: c[i] = (uint8_t)(c[i] + b); break;
            case 3: c[i] = (uint8_t)(c[i] + (a + b) / 2); break;
            case 4: c[i] = (uint8_t)(c[i] + paeth(a, b, cc)); break;
            }
        }
        prev = c;
        for (uint32_t x = 0; x < w; x++) {
            uint32_t r, g, bl, al = 255;
            if (depth < 8) {
                int per = 8 / depth, shift = 8 - depth - (int)(x % (uint32_t)per) * depth;
                int v = c[x / (uint32_t)per] >> shift & ((1 << depth) - 1);
                if (ctype == 3) { r = pal[v * 4]; g = pal[v * 4 + 1]; bl = pal[v * 4 + 2]; al = pal[v * 4 + 3]; }
                else { r = g = bl = (uint32_t)(v * 255 / ((1 << depth) - 1)); }
            } else {
                const uint8_t *s = c + x * (uint32_t)channels;
                switch (ctype) {
                case 0: r = g = bl = s[0]; break;
                case 2: r = s[0]; g = s[1]; bl = s[2]; break;
                case 3: r = pal[s[0] * 4]; g = pal[s[0] * 4 + 1]; bl = pal[s[0] * 4 + 2]; al = pal[s[0] * 4 + 3]; break;
                case 4: r = g = bl = s[0]; al = s[1]; break;
                default: r = s[0]; g = s[1]; bl = s[2]; al = s[3]; break;
                }
            }
            im->px[y * w + x] = al == 255 ? (r << 16 | g << 8 | bl) : blend((int)x, (int)y, r, g, bl, al);
        }
    }
    free(raw);
    return true;
}

// ---- BMP / PPM ------------------------------------------------------------------------

static bool load_bmp(const uint8_t *d, size_t n, struct image *im) {
    im->fmt = "BMP";
    if (n < 54 || d[0] != 'B' || d[1] != 'M') return fail("BMP imzası yok");
    uint32_t off = le32(d + 10);
    int32_t w = (int32_t)le32(d + 18), h = (int32_t)le32(d + 22);
    int bpp = le16(d + 28);
    uint32_t comp = le32(d + 30);
    if ((bpp != 24 && bpp != 32) || (comp != 0 && comp != 3)) return fail("sadece 24/32 bit sıkıştırmasız BMP");
    bool top_down = h < 0;
    if (top_down) h = -h;
    if (w <= 0 || !alloc_image(im, (uint32_t)w, (uint32_t)h)) return false;
    size_t stride = ((size_t)w * (size_t)bpp / 8 + 3) & ~(size_t)3;
    if (off > n || stride * (size_t)h > n - off) return fail("BMP bozuk (veri eksik)");
    for (int y = 0; y < h; y++) {
        const uint8_t *row = d + off + stride * (size_t)(top_down ? y : h - 1 - y);
        for (int x = 0; x < w; x++) {
            const uint8_t *s = row + x * (bpp / 8);
            im->px[y * w + x] = (uint32_t)s[2] << 16 | (uint32_t)s[1] << 8 | s[0];
        }
    }
    return true;
}

static bool load_ppm(const uint8_t *d, size_t n, struct image *im) {
    im->fmt = "PPM";
    size_t p = 2;
    uint32_t v[3];
    for (int k = 0; k < 3; k++) {
        while (p < n && (d[p] == ' ' || d[p] == '\n' || d[p] == '\r' || d[p] == '\t' || d[p] == '#')) {
            if (d[p] == '#') while (p < n && d[p] != '\n') p++;
            else p++;
        }
        v[k] = 0;
        while (p < n && d[p] >= '0' && d[p] <= '9') v[k] = v[k] * 10 + (uint32_t)(d[p++] - '0');
    }
    p++;
    if (v[2] != 255) return fail("sadece 8 bit PPM");
    if (!alloc_image(im, v[0], v[1])) return false;
    if ((size_t)v[0] * v[1] * 3 > n - p) return fail("PPM bozuk (veri eksik)");
    for (size_t i = 0; i < (size_t)v[0] * v[1]; i++)
        im->px[i] = (uint32_t)d[p + i * 3] << 16 | (uint32_t)d[p + i * 3 + 1] << 8 | d[p + i * 3 + 2];
    return true;
}

static bool load(const char *path, struct image *im) {
    memset(im, 0, sizeof *im);
    struct anka_stat st;
    if (stat(path, &st) < 0 || st.type) return fail("dosya bulunamadı");
    if (st.size > MAX_FILE) return fail("dosya çok büyük (en fazla 24 MiB)");
    uint8_t *d = malloc(st.size + 1);
    if (!d) return fail("bellek yetersiz");
    long n = file_read(path, d, st.size);
    bool ok;
    if (n < 8) ok = fail("dosya okunamadı");
    else if (d[0] == 0x89 && d[1] == 'P') ok = load_png(d, (size_t)n, im);
    else if (d[0] == 'B' && d[1] == 'M') ok = load_bmp(d, (size_t)n, im);
    else if (d[0] == 'P' && d[1] == '6') ok = load_ppm(d, (size_t)n, im);
    else ok = fail("tanınmayan biçim (PNG, BMP ya da PPM olmalı)");
    free(d);
    if (!ok) { free(im->px); im->px = NULL; }
    return ok;
}

// ---- pencere --------------------------------------------------------------------------

static struct canvas cv;
static int win, ww, wh;
static struct image img;
static char path[192], dir[192];
static int zoom;          // yüzde; 0 = sığdır
static int panx, pany;

static int fit_zoom(void) {
    int zx = (ww * 100) / img.w, zy = ((wh - BAR) * 100) / img.h;
    int z = zx < zy ? zx : zy;
    return z > 100 ? 100 : z < 1 ? 1 : z;
}

static void draw(void) {
    cv_fill(&cv, 0, 0, ww, wh, 0x14151F);
    int z = zoom ? zoom : fit_zoom();
    int dw = img.w * z / 100, dh = img.h * z / 100;
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    int vh = wh - BAR;
    if (panx > dw - ww) panx = dw - ww;
    if (pany > dh - vh) pany = dh - vh;
    if (panx < 0) panx = 0;
    if (pany < 0) pany = 0;
    int ox = dw < ww ? (ww - dw) / 2 : -panx, oy = dh < vh ? (vh - dh) / 2 : -pany;
    for (int y = 0; y < vh; y++) {
        int sy = y - oy;
        if (sy < 0 || sy >= dh) continue;
        const uint32_t *src = img.px + (size_t)(sy * img.h / dh) * (size_t)img.w;
        uint32_t *dst = cv.px + (size_t)y * (size_t)ww;
        for (int x = 0; x < ww; x++) {
            int sx = x - ox;
            if (sx >= 0 && sx < dw) dst[x] = src[sx * img.w / dw];
        }
    }
    cv_fill(&cv, 0, wh - BAR, ww, BAR, 0x2B2D42);
    char st[256];
    const char *name = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
    snprintf(st, sizeof st, "%s   %dx%d %s   %%%d%s", name, img.w, img.h, img.fmt, z, zoom ? "" : " (sığdır)");
    int used = 8 + cv_text(&cv, 8, wh - BAR + 3, st, 0xE0DED4, 1);
    // Yardım: sığan en uzun hâli (dar pencerede kısa ya da hiç)
    static const char *helps[] = { "+/- yakınlaş  0 sığdır  PgDn/PgUp sonraki", "+/-  0  PgDn/PgUp" };
    for (int i = 0; i < 2; i++) {
        int hw = cv_text_width(helps[i], 1);
        if (used + 24 + hw <= ww - 8) { cv_text(&cv, ww - 8 - hw, wh - BAR + 3, helps[i], 0x8D8B85, 1); break; }
    }
    win_draw(win, cv.px, ww, wh);
}

static bool is_image(const char *n) {
    size_t l = strlen(n);
    if (l < 4) return false;
    const char *e = n + l - 4;
    return !strcmp(e, ".png") || !strcmp(e, ".PNG") || !strcmp(e, ".bmp") || !strcmp(e, ".BMP") ||
           !strcmp(e, ".ppm") || !strcmp(e, ".PPM");
}

// Klasördeki sonraki/önceki resim (ada göre)
static bool neighbor(int dirn, char *out, size_t n) {
    static struct anka_dirent e[256];
    long cnt = readdir(dir, e, 256);
    const char *cur = strrchr(path, '/') + 1;
    const char *best = NULL;
    for (long i = 0; i < cnt; i++) {
        if (e[i].type || !is_image(e[i].name)) continue;
        int c = strcmp(e[i].name, cur);
        if ((dirn > 0 && c > 0 && (!best || strcmp(e[i].name, best) < 0)) ||
            (dirn < 0 && c < 0 && (!best || strcmp(e[i].name, best) > 0))) best = e[i].name;
    }
    if (!best) return false;
    snprintf(out, n, "%s%s%s", dir, strcmp(dir, "/") ? "/" : "", best);
    return true;
}

static void open_path(const char *p) {
    if (p[0] == '/') snprintf(path, sizeof path, "%s", p);
    else {
        char cwd[128];
        if (getcwd(cwd, sizeof cwd) < 0) snprintf(cwd, sizeof cwd, "/");
        snprintf(path, sizeof path, "%s%s%s", cwd, strcmp(cwd, "/") ? "/" : "", p);
    }
    snprintf(dir, sizeof dir, "%s", path);
    char *s = strrchr(dir, '/');
    if (s == dir) dir[1] = 0; else *s = 0;
}

int main(int argc, char **argv) {
    bool info = argc > 2 && !strcmp(argv[1], "-b");
    if (argc < 2 || (argc < 3 && info)) { eprintf("Kullanım: resim [-b] dosya.png|.bmp|.ppm\n"); return 1; }
    open_path(argv[info ? 2 : 1]);
    if (!load(path, &img)) { eprintf("resim: %s: %s\n", path, err); return 1; }
    if (info) {
        uint32_t h = 2166136261u;              // FNV-1a: R, G, B baytları satır satır
        for (size_t i = 0; i < (size_t)img.w * (size_t)img.h; i++)
            for (int sh = 16; sh >= 0; sh -= 8) { h ^= img.px[i] >> sh & 0xFF; h *= 16777619u; }
        printf("%s %dx%d özet %08x\n", img.fmt, img.w, img.h, h);
        return 0;
    }
    ww = WIN_MAX_W; wh = WIN_MAX_H;
    if (img.w <= ww && img.h + BAR <= wh) { ww = img.w < 420 ? 420 : img.w; wh = img.h + BAR < 160 ? 160 : img.h + BAR; }
    char title[96];
    snprintf(title, sizeof title, "Resim");
    win = win_create(ww, wh, title);
    if (win < 0 || !cv_init(&cv, ww, wh)) { eprintf("Pencere açılamadı\n"); return 1; }
    for (;;) {
        draw();
        struct win_event ev;
        if (!win_event(win, &ev, 1000)) continue;
        if (ev.type == EV_CLOSE) return 0;
        if (ev.type != EV_KEY) continue;
        uint32_t k = (uint32_t)ev.a;
        int z = zoom ? zoom : fit_zoom();
        if (k == 27 || k == 17) return 0;
        else if (k == '+' || k == '=') zoom = z * 3 / 2 > 800 ? 800 : z * 3 / 2;
        else if (k == '-') zoom = z * 2 / 3 < 5 ? 5 : z * 2 / 3;
        else if (k == '0') zoom = 0;
        else if (k == '1') zoom = 100;
        else if (k == TUS_SOL) panx -= ww / 4;
        else if (k == TUS_SAG) panx += ww / 4;
        else if (k == TUS_YUKARI) pany -= wh / 4;
        else if (k == TUS_ASAGI) pany += wh / 4;
        else if (k == TUS_SAYFA_ASAGI || k == TUS_SAYFA_YUKARI || k == ' ') {
            char next[192];
            if (neighbor(k == TUS_SAYFA_YUKARI ? -1 : 1, next, sizeof next)) {
                struct image old = img;
                char oldp[192];
                snprintf(oldp, sizeof oldp, "%s", path);
                open_path(next);
                if (load(path, &img)) { free(old.px); zoom = 0; panx = pany = 0; }
                else { img = old; snprintf(path, sizeof path, "%s", oldp); }
            }
        }
    }
}
