// Resim çözücüler (resim görüntüleyici ve Börü ortak): PNG (8 bit gri/RGB/RGBA/paletli, 1-8 bit palet,
// taramasız), JPEG (temel/baseline, 1 ya da 3 bileşen, 4:4:4 / 4:2:2 / 4:2:0, yeniden başlatma işaretleri),
// BMP (24/32 bit sıkıştırmasız), PPM (P6). Pikseller 0xAARRGGBB (A = 255: opak). Kayan nokta yok.
#include "anka.h"

static char err[96];
static uint32_t max_pixels;

const char *image_error(void) { return err; }

static bool fail(const char *m) { snprintf(err, sizeof err, "%s", m); return false; }

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0]; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static bool alloc_image(struct anka_image *im, uint32_t w, uint32_t h) {
    if (!w || !h || w > 16384 || h > 16384 || (uint64_t)w * h > max_pixels) return fail("resim çok büyük ya da boyutu geçersiz");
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

// fast: sonraki 9 bitle doğrudan arama (sym | uzunluk << 9; 0 = daha uzun kod, yavaş yol)
struct huff { uint16_t count[16], sym[288], fast[512]; };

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
    // Kanonik kodlar (MSB önce) → deflate bitleri LSB önce okur: ters çevirip tabloya yay
    memset(h->fast, 0, sizeof h->fast);
    uint16_t next[16];
    int code = 0;
    for (int l = 1; l < 16; l++) { code = (code + h->count[l - 1]) << 1; next[l] = (uint16_t)code; }
    for (int i = 0; i < n; i++) {
        int l = len[i];
        if (!l) continue;
        int c = next[l]++;
        if (l > 9) continue;
        int r = 0;
        for (int k = 0; k < l; k++) r |= ((c >> k) & 1) << (l - 1 - k);
        for (int f = r; f < 512; f += 1 << l) h->fast[f] = (uint16_t)(i | l << 9);
    }
    return true;
}

static int decode_sym(struct bits *b, const struct huff *h) {
    while (b->n < 9 && b->p < b->end) { b->buf |= (uint32_t)*b->p++ << b->n; b->n += 8; }
    uint16_t e = h->fast[b->buf & 511];
    if (e && (e >> 9) <= b->n) { b->buf >>= e >> 9; b->n -= e >> 9; return e & 511; }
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

uint32_t crc32(const void *data, size_t n, uint32_t crc) {
    static uint32_t tab[256];
    if (!tab[1]) for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        tab[i] = c;
    }
    const uint8_t *p = data;
    crc = ~crc;
    while (n--) crc = tab[(crc ^ *p++) & 255] ^ (crc >> 8);
    return ~crc;
}

// Ham deflate (RFC 1951). out: en fazla cap bayt; yazılan bayt sayısı ya da -1.
// used: okunan giriş baytı (gzip sonundaki CRC/boyut buradan okunur)
long inflate_raw(const void *inp, size_t inlen, void *outp, size_t cap, size_t *used) {
    const uint8_t *in = inp;
    uint8_t *out = outp;
    struct bits b = { in, in + inlen, 0, 0, false };
    size_t o = 0;
    static struct huff lit, dist;
    bool last;
    do {
        last = getbits(&b, 1);
        uint32_t type = getbits(&b, 2);
        if (type == 0) {                                    // saklanmış blok
            b.p -= b.n / 8; b.buf = 0; b.n = 0;             // bayt sınırına hizala (önden okunan tam baytlar geri)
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
    if (used) *used = (size_t)(b.p - in) - (size_t)(b.n / 8);
    return b.bad ? -1 : (long)o;
}

// ---- PNG --------------------------------------------------------------------------

static int paeth(int a, int b, int c) {
    int p = a + b - c, pa = p > a ? p - a : a - p, pb = p > b ? p - b : b - p, pc = p > c ? p - c : c - p;
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

static bool load_png(const uint8_t *d, size_t n, struct anka_image *im) {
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
    long got = inflate_raw(z + 2, zlen - 2, raw, raw_len, NULL);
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
            im->px[y * w + x] = al << 24 | r << 16 | g << 8 | bl;
        }
    }
    free(raw);
    return true;
}

// ---- BMP / PPM ------------------------------------------------------------------------

static bool load_bmp(const uint8_t *d, size_t n, struct anka_image *im) {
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
            im->px[y * w + x] = 0xFF000000u | (uint32_t)s[2] << 16 | (uint32_t)s[1] << 8 | s[0];
        }
    }
    return true;
}

static bool load_ppm(const uint8_t *d, size_t n, struct anka_image *im) {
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
        im->px[i] = 0xFF000000u | (uint32_t)d[p + i * 3] << 16 | (uint32_t)d[p + i * 3 + 1] << 8 | d[p + i * 3 + 2];
    return true;
}


// ---- JPEG (temel) ------------------------------------------------------------------------

static const uint8_t zigzag[64 + 16] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
    63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63 };   // bozuk dosyada taşmasın

struct jhuff { uint8_t fast[512]; uint16_t code[256]; uint8_t size[257], vals[256]; uint32_t maxcode[18]; int delta[17]; };

struct jcomp { int id, h, v, tq, td, ta, dc; int bw, bh; uint8_t *data; };   // data: bileşen düzlemi (bw*8 x bh*8)

struct jpeg {
    const uint8_t *p, *end;
    uint32_t buf; int bits; bool marker;           // bit okuyucu (MSB hizalı)
    uint16_t q[4][64];
    struct jhuff hd[4], ha[4];
    struct jcomp c[3]; int nc;
    int w, h, hmax, vmax, restart;
    bool bad;
};

static bool jhuff_build(struct jhuff *h, const uint8_t *count) {
    int k = 0;
    for (int j = 0; j < 16; j++)
        for (int i = 0; i < count[j]; i++) { if (k >= 256) return false; h->size[k++] = (uint8_t)(j + 1); }
    h->size[k] = 0;
    uint32_t code = 0;
    k = 0;
    for (int j = 1; j <= 16; j++) {
        h->delta[j] = k - (int)code;
        while (h->size[k] == j) h->code[k++] = (uint16_t)code++;
        if (code - 1 >= (1u << j) && h->size[k - 1] == j) return false;
        h->maxcode[j] = code << (16 - j);
        code <<= 1;
    }
    h->maxcode[17] = 0xFFFFFFFF;
    memset(h->fast, 255, sizeof h->fast);
    for (int i = 0; i < k; i++) {
        int s = h->size[i];
        if (s <= 9) {
            int c = h->code[i] << (9 - s), m = 1 << (9 - s);
            for (int j = 0; j < m; j++) h->fast[c + j] = (uint8_t)i;
        }
    }
    return true;
}

static void jfill(struct jpeg *j) {
    while (j->bits <= 24) {
        uint32_t b = 0;
        if (!j->marker && j->p < j->end) {
            b = *j->p;
            if (b == 0xFF) {
                uint8_t nx = j->p + 1 < j->end ? j->p[1] : 0xD9;
                if (nx == 0) j->p += 2;                     // doldurma baytı: FF 00 -> FF
                else { j->marker = true; b = 0; }           // işaret: dur, sıfır besle
            } else j->p++;
        }
        j->buf |= b << (24 - j->bits);
        j->bits += 8;
    }
}

static int jdecode(struct jpeg *j, const struct jhuff *h) {
    jfill(j);
    int k = h->fast[j->buf >> 23];
    if (k < 255) {
        int s = h->size[k];
        j->buf <<= s; j->bits -= s;
        return h->vals[k];
    }
    uint32_t t = j->buf >> 16;
    for (k = 10; t >= h->maxcode[k]; k++) {}
    if (k == 17) { j->bad = true; return 0; }
    int c = (int)(j->buf >> (32 - k)) + h->delta[k];
    j->buf <<= k; j->bits -= k;
    if (c < 0 || c > 255) { j->bad = true; return 0; }
    return h->vals[c];
}

static int jextend(struct jpeg *j, int s) {
    if (!s) return 0;
    jfill(j);
    int v = (int)(j->buf >> (32 - s));
    j->buf <<= s; j->bits -= s;
    return v < (1 << (s - 1)) ? v - (1 << s) + 1 : v;
}

static inline uint8_t clamp8(int x) { return x < 0 ? 0 : x > 255 ? 255 : (uint8_t)x; }

// Tamsayı ters DCT (jidctint türü, 12 bit sabit nokta)
#define IDCT_1D(s0, s1, s2, s3, s4, s5, s6, s7) \
    int t0, t1, t2, t3, p1, p2, p3, p4, p5, x0, x1, x2, x3; \
    p2 = s2; p3 = s6; \
    p1 = (p2 + p3) * 2217; t2 = p1 + p3 * -7567; t3 = p1 + p2 * 3135; \
    p2 = s0; p3 = s4; t0 = (p2 + p3) * 4096; t1 = (p2 - p3) * 4096; \
    x0 = t0 + t3; x3 = t0 - t3; x1 = t1 + t2; x2 = t1 - t2; \
    t0 = s7; t1 = s5; t2 = s3; t3 = s1; \
    p3 = t0 + t2; p4 = t1 + t3; p1 = t0 + t3; p2 = t1 + t2; \
    p5 = (p3 + p4) * 4816; \
    t0 = t0 * 1223; t1 = t1 * 8410; t2 = t2 * 12586; t3 = t3 * 6149; \
    p1 = p5 + p1 * -3685; p2 = p5 + p2 * -10497; p3 = p3 * -8034; p4 = p4 * -1597; \
    t3 += p1 + p4; t2 += p2 + p3; t1 += p2 + p4; t0 += p1 + p3;

static void jidct(uint8_t *out, int stride, const int16_t *d) {
    int v[64];
    for (int i = 0; i < 8; i++) {
        const int16_t *c = d + i;
        int *o = v + i;
        if (!c[8] && !c[16] && !c[24] && !c[32] && !c[40] && !c[48] && !c[56]) {
            int dc = c[0] * 4;
            for (int k = 0; k < 8; k++) o[k * 8] = dc;
            continue;
        }
        IDCT_1D(c[0], c[8], c[16], c[24], c[32], c[40], c[48], c[56])
        x0 += 512; x1 += 512; x2 += 512; x3 += 512;
        o[0] = (x0 + t3) >> 10; o[56] = (x0 - t3) >> 10;
        o[8] = (x1 + t2) >> 10; o[48] = (x1 - t2) >> 10;
        o[16] = (x2 + t1) >> 10; o[40] = (x2 - t1) >> 10;
        o[24] = (x3 + t0) >> 10; o[32] = (x3 - t0) >> 10;
    }
    for (int i = 0; i < 8; i++, out += stride) {
        const int *r = v + i * 8;
        IDCT_1D(r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7])
        x0 += 65536 + (128 << 17); x1 += 65536 + (128 << 17); x2 += 65536 + (128 << 17); x3 += 65536 + (128 << 17);
        out[0] = clamp8((x0 + t3) >> 17); out[7] = clamp8((x0 - t3) >> 17);
        out[1] = clamp8((x1 + t2) >> 17); out[6] = clamp8((x1 - t2) >> 17);
        out[2] = clamp8((x2 + t1) >> 17); out[5] = clamp8((x2 - t1) >> 17);
        out[3] = clamp8((x3 + t0) >> 17); out[4] = clamp8((x3 - t0) >> 17);
    }
}

static void jblock(struct jpeg *j, struct jcomp *c, int bx, int by) {
    int16_t d[64];
    memset(d, 0, sizeof d);
    const uint16_t *q = j->q[c->tq];
    int t = jdecode(j, &j->hd[c->td]);
    if (t > 16) { j->bad = true; return; }
    c->dc += jextend(j, t);
    d[0] = (int16_t)(c->dc * q[0]);
    for (int k = 1; k < 64; ) {
        int rs = jdecode(j, &j->ha[c->ta]), r = rs >> 4, s = rs & 15;
        if (!s) { if (r != 15) break; k += 16; continue; }
        k += r;
        if (k > 63) { j->bad = true; return; }
        d[zigzag[k]] = (int16_t)(jextend(j, s) * q[k]);
        k++;
    }
    if (bx < c->bw && by < c->bh) jidct(c->data + (size_t)by * 8 * (size_t)(c->bw * 8) + (size_t)bx * 8, c->bw * 8, d);
}

// Yeniden başlatma: bit tamponunu at, RSTn işaretini geç, DC tahminlerini sıfırla
static void jrestart(struct jpeg *j) {
    j->buf = 0; j->bits = 0; j->marker = false;
    while (j->p + 1 < j->end && !(j->p[0] == 0xFF && j->p[1] >= 0xD0 && j->p[1] <= 0xD7)) j->p++;
    if (j->p + 1 < j->end) j->p += 2;
    for (int i = 0; i < j->nc; i++) j->c[i].dc = 0;
}

static bool jscan(struct jpeg *j, const uint8_t *s, int len) {
    int ns = s[0];
    if (ns < 1 || ns > 3 || len < 4 + 2 * ns) return fail("JPEG taraması bozuk");
    struct jcomp *sc[3];
    for (int i = 0; i < ns; i++) {
        sc[i] = NULL;
        for (int k = 0; k < j->nc; k++) if (j->c[k].id == s[1 + i * 2]) sc[i] = &j->c[k];
        if (!sc[i]) return fail("JPEG taraması bilinmeyen bileşen");
        sc[i]->td = s[2 + i * 2] >> 4 & 3;
        sc[i]->ta = s[2 + i * 2] & 3;
        sc[i]->dc = 0;
    }
    j->buf = 0; j->bits = 0; j->marker = false;
    int left = j->restart;
    if (ns == 1) {                                          // tek bileşen: blok blok
        struct jcomp *c = sc[0];
        int bw = (j->w * c->h / j->hmax + 7) / 8, bh = (j->h * c->v / j->vmax + 7) / 8;
        for (int by = 0; by < bh && !j->bad; by++)
            for (int bx = 0; bx < bw && !j->bad; bx++) {
                if (j->restart && !left--) { jrestart(j); left = j->restart - 1; }
                jblock(j, c, bx, by);
            }
    } else {
        int mx = (j->w + 8 * j->hmax - 1) / (8 * j->hmax), my = (j->h + 8 * j->vmax - 1) / (8 * j->vmax);
        for (int y = 0; y < my && !j->bad; y++)
            for (int x = 0; x < mx && !j->bad; x++) {
                if (j->restart && !left--) { jrestart(j); left = j->restart - 1; }
                for (int i = 0; i < ns; i++)
                    for (int v = 0; v < sc[i]->v; v++)
                        for (int h = 0; h < sc[i]->h; h++) jblock(j, sc[i], x * sc[i]->h + h, y * sc[i]->v + v);
            }
    }
    if (j->bad) return fail("JPEG verisi bozuk");
    return true;
}

static bool load_jpeg(const uint8_t *d, size_t n, struct anka_image *im) {
    im->fmt = "JPEG";
    struct jpeg *j = calloc(1, sizeof *j);
    if (!j) return fail("bellek yetersiz");
    bool ok = false, frame = false, scanned = false;
    size_t p = 2;
    while (p + 4 <= n) {
        if (d[p] != 0xFF) { p++; continue; }
        int m = d[p + 1];
        if (m == 0xFF) { p++; continue; }
        if (m == 0xD9) break;
        if (m == 0xD8 || (m >= 0xD0 && m <= 0xD7) || m == 0x01) { p += 2; continue; }
        size_t len = (size_t)d[p + 2] << 8 | d[p + 3];
        if (len < 2 || p + 2 + len > n) { fail("JPEG bozuk (parça taşıyor)"); goto out; }
        const uint8_t *s = d + p + 4;
        int sl = (int)len - 2;
        if (m == 0xDB) {                                    // nicemleme tabloları
            for (int o = 0; o < sl; ) {
                int pq = s[o] >> 4, tq = s[o] & 3;
                o++;
                for (int k = 0; k < 64 && o < sl; k++) { j->q[tq][k] = pq ? (uint16_t)(s[o] << 8 | s[o + 1]) : s[o]; o += pq ? 2 : 1; }
            }
        } else if (m == 0xC4) {                             // Huffman tabloları
            for (int o = 0; o + 17 <= sl; ) {
                int tc = s[o] >> 4, th = s[o] & 3, total = 0;
                for (int k = 0; k < 16; k++) total += s[o + 1 + k];
                if (o + 17 + total > sl || total > 256) { fail("JPEG Huffman tablosu bozuk"); goto out; }
                struct jhuff *h = tc ? &j->ha[th] : &j->hd[th];
                if (!jhuff_build(h, s + o + 1)) { fail("JPEG Huffman tablosu bozuk"); goto out; }
                memcpy(h->vals, s + o + 17, (size_t)total);
                o += 17 + total;
            }
        } else if (m == 0xDD && sl >= 2) {
            j->restart = s[0] << 8 | s[1];
        } else if (m == 0xC0 || m == 0xC1) {                // temel çerçeve
            if (sl < 6) { fail("JPEG çerçevesi bozuk"); goto out; }
            if (s[0] != 8) { fail("sadece 8 bit JPEG"); goto out; }
            j->h = s[1] << 8 | s[2];
            j->w = s[3] << 8 | s[4];
            j->nc = s[5];
            if ((j->nc != 1 && j->nc != 3) || sl < 6 + 3 * j->nc) { fail("JPEG: 1 ya da 3 bileşenli olmalı (CMYK desteklenmiyor)"); goto out; }
            if (!j->w || !j->h) { fail("JPEG boyutu yok"); goto out; }
            j->hmax = j->vmax = 1;
            for (int i = 0; i < j->nc; i++) {
                struct jcomp *c = &j->c[i];
                c->id = s[6 + i * 3];
                c->h = s[7 + i * 3] >> 4;
                c->v = s[7 + i * 3] & 15;
                c->tq = s[8 + i * 3] & 3;
                if (c->h < 1 || c->h > 2 || c->v < 1 || c->v > 2) { fail("JPEG örnekleme desteklenmiyor"); goto out; }
                if (c->h > j->hmax) j->hmax = c->h;
                if (c->v > j->vmax) j->vmax = c->v;
            }
            if (!alloc_image(im, (uint32_t)j->w, (uint32_t)j->h)) goto out;
            int mx = (j->w + 8 * j->hmax - 1) / (8 * j->hmax), my = (j->h + 8 * j->vmax - 1) / (8 * j->vmax);
            for (int i = 0; i < j->nc; i++) {
                struct jcomp *c = &j->c[i];
                c->bw = mx * c->h;
                c->bh = my * c->v;
                c->data = calloc((size_t)c->bw * 64, (size_t)c->bh);
                if (!c->data) { fail("bellek yetersiz"); goto out; }
            }
            frame = true;
        } else if (m == 0xC2 || m == 0xC6 || m == 0xCA) {
            fail("progresif JPEG desteklenmiyor"); goto out;
        } else if ((m >= 0xC3 && m <= 0xCF) && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            fail("bu JPEG türü desteklenmiyor (kayıpsız/aritmetik)"); goto out;
        } else if (m == 0xDA) {
            if (!frame) { fail("JPEG: çerçeveden önce tarama"); goto out; }
            j->p = s + sl;
            j->end = d + n;
            if (!jscan(j, s, sl)) goto out;
            scanned = true;
            p = (size_t)(j->p - d);                         // işarete kadar geldi
            continue;
        }
        p += 2 + len;
    }
    if (!scanned) { fail("JPEG'de resim verisi yok"); goto out; }
    // Renk dönüşümü (YCbCr -> RGB), alt örneklenmiş bileşenler en yakın komşuyla büyütülür
    for (int y = 0; y < j->h; y++) {
        uint32_t *row = im->px + (size_t)y * (size_t)j->w;
        const uint8_t *Y = j->c[0].data + (size_t)(y * j->c[0].v / j->vmax) * (size_t)(j->c[0].bw * 8);
        if (j->nc == 1) {
            for (int x = 0; x < j->w; x++) { uint32_t g = Y[x * j->c[0].h / j->hmax]; row[x] = 0xFF000000u | g << 16 | g << 8 | g; }
            continue;
        }
        const uint8_t *Cb = j->c[1].data + (size_t)(y * j->c[1].v / j->vmax) * (size_t)(j->c[1].bw * 8);
        const uint8_t *Cr = j->c[2].data + (size_t)(y * j->c[2].v / j->vmax) * (size_t)(j->c[2].bw * 8);
        for (int x = 0; x < j->w; x++) {
            int yy = Y[x * j->c[0].h / j->hmax] << 16;
            int cb = Cb[x * j->c[1].h / j->hmax] - 128, cr = Cr[x * j->c[2].h / j->hmax] - 128;
            int r = (yy + 91881 * cr + 32768) >> 16;
            int g = (yy - 22554 * cb - 46802 * cr + 32768) >> 16;
            int b = (yy + 116130 * cb + 32768) >> 16;
            row[x] = 0xFF000000u | (uint32_t)clamp8(r) << 16 | (uint32_t)clamp8(g) << 8 | clamp8(b);
        }
    }
    ok = true;
out:
    for (int i = 0; i < 3; i++) free(j->c[i].data);
    free(j);
    return ok;
}

bool image_decode(const uint8_t *d, size_t n, struct anka_image *im, uint32_t max_px) {
    memset(im, 0, sizeof *im);
    err[0] = 0;
    max_pixels = max_px ? max_px : 4096u * 4096u;
    bool ok;
    if (n < 8) ok = fail("dosya çok kısa");
    else if (d[0] == 0x89 && d[1] == 'P') ok = load_png(d, n, im);
    else if (d[0] == 0xFF && d[1] == 0xD8) ok = load_jpeg(d, n, im);
    else if (d[0] == 'B' && d[1] == 'M') ok = load_bmp(d, n, im);
    else if (d[0] == 'P' && d[1] == '6') ok = load_ppm(d, n, im);
    else if (!memcmp(d, "GIF8", 4)) ok = fail("GIF desteklenmiyor");
    else if (!memcmp(d, "RIFF", 4) && !memcmp(d + 8, "WEBP", 4)) ok = fail("WebP desteklenmiyor");
    else ok = fail("tanınmayan biçim (PNG, JPEG, BMP ya da PPM olmalı)");
    if (!ok) { free(im->px); im->px = NULL; }
    return ok;
}
