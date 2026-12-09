// acar (Açar): arşiv açıcı — zip (saklı / deflate), tar, tar.gz / .tgz, tek dosyalık .gz.
//   acar arsiv.zip            arşivin yanındaki "arsiv" klasörüne açar (varsa "arsiv (2)")
//   acar arsiv.zip hedef      hedef klasöre açar
//   acar -l arsiv.zip         içindekileri listeler
// Güvenlik: mutlak yollar göreliye çevrilir, ".." içeren girdiler atlanır; CRC32 denetlenir.
#include "anka.h"

#define MAX_ARCHIVE (64u << 20)

static bool list_only;
static char dest[256];
static int nfiles, ndirs, nskipped, shortened;
static uint64_t nbytes;
static bool bad;

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static size_t strnlen(const char *s, size_t max) { size_t n = 0; while (n < max && s[n]) n++; return n; }

static bool ends(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf);
    if (a < b) return false;
    for (size_t i = 0; i < b; i++) {
        char x = s[a - b + i], y = suf[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (x != y) return false;
    }
    return true;
}

static bool exists(const char *p) { struct anka_stat st; return stat(p, &st) == 0; }

// Arşivdeki adı güvenli bir göreli yola çevirir: "/" ve "./" baştan atılır, "\" → "/",
// ".." bileşeni varsa false. out boşsa (ör. "./") girdi kökün kendisi.
static bool safe_path(const char *name, size_t len, char *out, size_t cap) {
    size_t o = 0;
    size_t i = 0;
    while (i < len) {
        while (i < len && (name[i] == '/' || name[i] == '\\')) i++;
        size_t s = i;
        while (i < len && name[i] != '/' && name[i] != '\\') i++;
        size_t n = i - s;
        if (!n || (n == 1 && name[s] == '.')) continue;
        if (n == 2 && name[s] == '.' && name[s + 1] == '.') return false;
        // Dosya sistemi bileşen başına 63 bayt: uzunsa kısalt ("ad~.uzantı"), UTF-8 sınırında kes
        size_t ext = 0, keep = n;
        if (n > 63) {
            for (size_t k = n; k > 0 && n - k < 16; k--) if (name[s + k - 1] == '.') { ext = n - k + 1; break; }
            keep = 63 - ext - 1;
            while (keep && ((unsigned char)name[s + keep] & 0xC0) == 0x80) keep--;
            shortened++;
        }
        if (o + n + 2 > cap) return false;
        if (o) out[o++] = '/';
        for (size_t k = 0; k < n; k++) {
            if (k == keep) { out[o++] = '~'; k = n - ext; if (k >= n) break; }
            char c = name[s + k];
            out[o++] = (c == ':' || (unsigned char)c < 32) ? '_' : c;
        }
    }
    out[o] = 0;
    return true;
}

static void make_parents(const char *full) {
    char d[512];
    snprintf(d, sizeof d, "%s", full);
    char *sl = strrchr(d, '/');
    if (sl && sl != d) { *sl = 0; mkdir(d, true); }
}

static void put_dir(const char *name, size_t len) {
    char rel[384], full[512];
    if (!safe_path(name, len, rel, sizeof rel)) { eprintf("acar: atlandı (güvensiz yol): %.*s\n", (int)len, name); nskipped++; return; }
    if (!rel[0]) return;
    if (list_only) { printf("  %s/\n", rel); ndirs++; return; }
    snprintf(full, sizeof full, "%s/%s", dest, rel);
    if (mkdir(full, true) < 0 && !exists(full)) { eprintf("acar: klasör oluşturulamadı: %s\n", full); bad = true; return; }
    ndirs++;
}

static void put_file(const char *name, size_t len, const uint8_t *data, size_t n) {
    char rel[384], full[512];
    if (!safe_path(name, len, rel, sizeof rel) || !rel[0]) { eprintf("acar: atlandı (güvensiz yol): %.*s\n", (int)len, name); nskipped++; return; }
    nfiles++;
    nbytes += n;
    if (list_only) { printf("  %s  (%lu bayt)\n", rel, (unsigned long)n); return; }
    snprintf(full, sizeof full, "%s/%s", dest, rel);
    make_parents(full);
    if (file_write(full, data, n, false) < 0) { eprintf("acar: yazılamadı: %s\n", full); bad = true; nfiles--; nbytes -= n; }
}

// ---- zip -----------------------------------------------------------------------------

static bool unzip(const uint8_t *z, size_t n) {
    // Merkezi dizin sonu (EOCD): sondan geriye ara (en çok 64 KB yorum)
    size_t lo = n > 65557 ? n - 65557 : 0;
    long eocd = -1;
    for (size_t i = n >= 22 ? n - 22 : 0; n >= 22; i--) {
        if (le32(z + i) == 0x06054b50) { eocd = (long)i; break; }
        if (i == lo) break;
    }
    if (eocd < 0) { eprintf("acar: zip sonu bulunamadı (bozuk ya da yarım dosya)\n"); return false; }
    uint32_t count = le16(z + eocd + 10), cd_size = le32(z + eocd + 12), cd_off = le32(z + eocd + 16);
    if (count == 0xFFFF || cd_off == 0xFFFFFFFFu) { eprintf("acar: ZIP64 desteklenmiyor\n"); return false; }
    if ((uint64_t)cd_off + cd_size > (uint64_t)eocd) { eprintf("acar: zip dizini bozuk\n"); return false; }
    size_t p = cd_off;
    for (uint32_t k = 0; k < count; k++) {
        if (p + 46 > (size_t)eocd || le32(z + p) != 0x02014b50) { eprintf("acar: zip dizini bozuk\n"); return false; }
        uint16_t flags = le16(z + p + 8), method = le16(z + p + 10);
        uint32_t crc = le32(z + p + 16), csize = le32(z + p + 20), usize = le32(z + p + 24);
        uint16_t nlen = le16(z + p + 28), xlen = le16(z + p + 30), clen = le16(z + p + 32);
        uint32_t loff = le32(z + p + 42);
        const char *name = (const char *)z + p + 46;
        p += 46u + nlen + xlen + clen;
        if (p > (size_t)eocd) { eprintf("acar: zip dizini bozuk\n"); return false; }
        if (nlen && (name[nlen - 1] == '/' || name[nlen - 1] == '\\')) { put_dir(name, nlen); continue; }
        if (flags & 1) { eprintf("acar: atlandı (şifreli): %.*s\n", (int)nlen, name); nskipped++; continue; }
        if (csize == 0xFFFFFFFFu || usize == 0xFFFFFFFFu) { eprintf("acar: ZIP64 desteklenmiyor\n"); return false; }
        if ((uint64_t)loff + 30 > n || le32(z + loff) != 0x04034b50) { eprintf("acar: yerel başlık bozuk: %.*s\n", (int)nlen, name); bad = true; continue; }
        size_t data = (size_t)loff + 30 + le16(z + loff + 26) + le16(z + loff + 28);
        if ((uint64_t)data + csize > n) { eprintf("acar: yarım dosya: %.*s\n", (int)nlen, name); bad = true; continue; }
        if (list_only) { put_file(name, nlen, NULL, usize); continue; }
        if (method == 0) {
            if (csize != usize || crc32(z + data, usize, 0) != crc) { eprintf("acar: CRC hatası: %.*s\n", (int)nlen, name); bad = true; continue; }
            put_file(name, nlen, z + data, usize);
        } else if (method == 8) {
            uint8_t *out = malloc(usize ? usize : 1);
            if (!out) { eprintf("acar: bellek yetersiz: %.*s (%lu bayt)\n", (int)nlen, name, (unsigned long)usize); bad = true; continue; }
            long got = inflate_raw(z + data, csize, out, usize, NULL);
            if (got != (long)usize || crc32(out, usize, 0) != crc) eprintf("acar: bozuk veri: %.*s\n", (int)nlen, name), bad = true;
            else put_file(name, nlen, out, usize);
            free(out);
        } else {
            eprintf("acar: atlandı (sıkıştırma yöntemi %u desteklenmiyor): %.*s\n", method, (int)nlen, name);
            nskipped++;
        }
    }
    return true;
}

// ---- tar -----------------------------------------------------------------------------

static uint64_t octal(const uint8_t *p, int n) {
    if (p[0] & 0x80) {                                   // GNU ikili boyut
        uint64_t v = 0;
        for (int i = 1; i < n; i++) v = v << 8 | p[i];
        return v;
    }
    uint64_t v = 0;
    int i = 0;
    while (i < n && (p[i] == ' ' || p[i] == 0)) i++;
    for (; i < n && p[i] >= '0' && p[i] <= '7'; i++) v = v * 8 + (uint64_t)(p[i] - '0');
    return v;
}

static bool is_tar(const uint8_t *d, size_t n) {
    if (n < 512) return false;
    if (!memcmp(d + 257, "ustar", 5)) return true;
    unsigned sum = 0;                                   // eski tar: başlık sağlaması
    for (int i = 0; i < 512; i++) sum += (i >= 148 && i < 156) ? ' ' : d[i];
    return d[0] && sum == octal(d + 148, 8);
}

static bool untar(const uint8_t *d, size_t n) {
    size_t p = 0;
    char longname[512];
    longname[0] = 0;
    while (p + 512 <= n) {
        const uint8_t *h = d + p;
        bool zero = true;
        for (int i = 0; i < 512 && zero; i++) zero = !h[i];
        if (zero) break;                                // arşiv sonu
        uint64_t size = octal(h + 124, 12);
        char type = (char)h[156];
        size_t body = p + 512;
        if (body + size > n) { eprintf("acar: tar yarım kalmış\n"); return false; }
        char name[512];
        if (longname[0]) { snprintf(name, sizeof name, "%s", longname); longname[0] = 0; }
        else {
            size_t nl = strnlen((const char *)h, 100), pl = 0;
            if (!memcmp(h + 257, "ustar", 5)) pl = strnlen((const char *)h + 345, 155);
            if (pl) snprintf(name, sizeof name, "%.*s/%.*s", (int)pl, (const char *)h + 345, (int)nl, (const char *)h);
            else snprintf(name, sizeof name, "%.*s", (int)nl, (const char *)h);
        }
        if (type == 'L') {                              // GNU uzun ad: sonraki girdinin adı
            snprintf(longname, sizeof longname, "%.*s", (int)strnlen((const char *)d + body, size), (const char *)d + body);
        } else if (type == 'x') {                       // pax: "uzunluk path=değer\n" kayıtları
            size_t q = body;
            while (q < body + size) {
                size_t len = 0, r = q;
                while (r < body + size && d[r] >= '0' && d[r] <= '9') len = len * 10 + (size_t)(d[r++] - '0');
                if (!len || q + len > body + size) break;
                if (r + 6 <= q + len && !memcmp(d + r, " path=", 6)) {
                    size_t vs = r + 6, ve = q + len - 1;
                    snprintf(longname, sizeof longname, "%.*s", (int)(ve - vs), (const char *)d + vs);
                }
                q += len;
            }
        } else if (type == 'g') {
            // genel pax başlığı: yok say
        } else if (type == '5') put_dir(name, strlen(name));
        else if (type == '0' || type == 0 || type == '7') put_file(name, strlen(name), d + body, size);
        else { eprintf("acar: atlandı (bağlantı / özel dosya): %s\n", name); nskipped++; }
        p = body + ((size + 511) & ~(uint64_t)511);
    }
    return true;
}

// ---- gzip ----------------------------------------------------------------------------

// gzip üyesini açar; *out malloc'lu. fname: başlıktaki özgün ad (varsa)
static bool gunzip(const uint8_t *z, size_t n, uint8_t **out, size_t *outlen, char *fname, size_t fcap) {
    if (n < 18 || z[0] != 0x1f || z[1] != 0x8b || z[2] != 8) { eprintf("acar: gzip başlığı bozuk\n"); return false; }
    uint8_t fl = z[3];
    size_t p = 10;
    if (fl & 4) { if (p + 2 > n) return false; p += 2u + le16(z + p); }
    fname[0] = 0;
    if (fl & 8) { size_t s = p; while (p < n && z[p]) p++; snprintf(fname, fcap, "%.*s", (int)(p - s), (const char *)z + s); p++; }
    if (fl & 16) { while (p < n && z[p]) p++; p++; }
    if (fl & 2) p += 2;
    if (p + 8 > n) { eprintf("acar: gzip yarım\n"); return false; }
    uint32_t isize = le32(z + n - 4);                   // tek üye varsayımı; boyut mod 2^32
    if (isize > MAX_ARCHIVE * 4u) { eprintf("acar: açılmış boyut çok büyük (%lu bayt)\n", (unsigned long)isize); return false; }
    uint8_t *o = malloc(isize ? isize : 1);
    if (!o) { eprintf("acar: bellek yetersiz (%lu bayt)\n", (unsigned long)isize); return false; }
    size_t used;
    long got = inflate_raw(z + p, n - p - 8, o, isize, &used);
    if (got != (long)isize || p + used + 8 > n || crc32(o, isize, 0) != le32(z + p + used)) {
        eprintf("acar: gzip verisi bozuk\n");
        free(o);
        return false;
    }
    *out = o;
    *outlen = isize;
    return true;
}

// ---- ana -----------------------------------------------------------------------------

static void base_name(const char *path, char *out, size_t cap) {
    const char *b = strrchr(path, '/');
    b = b ? b + 1 : path;
    snprintf(out, cap, "%s", b);
    static const char *ext[] = { ".tar.gz", ".tgz", ".tar", ".zip", ".gz" };
    for (int i = 0; i < 5; i++)
        if (ends(out, ext[i]) && strlen(out) > strlen(ext[i])) { out[strlen(out) - strlen(ext[i])] = 0; break; }
}

int main(int argc, char **argv) {
    int a = 1;
    if (a < argc && !strcmp(argv[a], "-l")) { list_only = true; a++; }
    if (a >= argc || a + 2 < argc) {
        eprintf("kullanım: acar [-l] arşiv [hedef_klasör]   (zip, tar, tar.gz, tgz, gz)\n");
        return 2;
    }
    const char *path = argv[a];
    struct anka_stat st;
    if (stat(path, &st) < 0 || st.type == 1) { eprintf("acar: dosya yok: %s\n", path); return 1; }
    if (st.size > MAX_ARCHIVE) { eprintf("acar: arşiv çok büyük (en çok 64 MB)\n"); return 1; }
    uint8_t *d = malloc(st.size ? st.size : 1);
    if (!d) { eprintf("acar: bellek yetersiz\n"); return 1; }
    long n = file_read(path, d, st.size);
    if (n < 0) { eprintf("acar: okunamadı: %s\n", path); return 1; }

    char bn[160];
    base_name(path, bn, sizeof bn);
    if (!list_only) {
        if (a + 1 < argc) snprintf(dest, sizeof dest, "%s", argv[a + 1]);
        else {                                          // arşivin yanına, çakışırsa "ad (2)"
            char dir[200];
            snprintf(dir, sizeof dir, "%s", path);
            char *sl = strrchr(dir, '/');
            if (sl) { if (sl == dir) sl[1] = 0; else *sl = 0; } else snprintf(dir, sizeof dir, ".");
            const char *sep = dir[strlen(dir) - 1] == '/' ? "" : "/";
            snprintf(dest, sizeof dest, "%s%s%s", dir, sep, bn);
            for (int i = 2; exists(dest) && i < 100; i++) snprintf(dest, sizeof dest, "%s%s%s (%d)", dir, sep, bn, i);
        }
        if (mkdir(dest, true) < 0 && !exists(dest)) { eprintf("acar: klasör oluşturulamadı: %s\n", dest); return 1; }
    }

    uint64_t t0 = uptime_ms();
    bool ok;
    if (n >= 4 && le32(d) == 0x04034b50) ok = unzip(d, (size_t)n);
    else if (n >= 22 && le32(d) == 0x06054b50) ok = true;               // boş zip
    else if (n >= 3 && d[0] == 0x1f && d[1] == 0x8b) {
        uint8_t *u; size_t ul; char fname[160];
        ok = gunzip(d, (size_t)n, &u, &ul, fname, sizeof fname);
        if (ok) {
            if (is_tar(u, ul)) ok = untar(u, ul);
            else if (!list_only && a + 1 >= argc) {      // tek dosya, hedef verilmedi: gunzip gibi arşivin yanına
                unlink(dest, false);                     // az önce açılan boş klasör; aynı ad dosyaya kalır
                if (file_write(dest, u, ul, false) < 0) { eprintf("acar: yazılamadı: %s\n", dest); ok = false; }
                else { nfiles = 1; nbytes = ul; }
            } else {                                     // listede ya da hedef klasöre: özgün ad ya da .gz'siz ad
                const char *nm = fname[0] ? fname : bn;
                const char *sl = strrchr(nm, '/');
                put_file(sl ? sl + 1 : nm, strlen(sl ? sl + 1 : nm), u, ul);
            }
            free(u);
        }
    } else if (is_tar(d, (size_t)n)) ok = untar(d, (size_t)n);
    else { eprintf("acar: tanınmayan arşiv türü (zip, tar, tar.gz, gz desteklenir)\n"); ok = false; }
    free(d);

    if (!ok && !list_only && !nfiles && !ndirs) unlink(dest, true);   // hiçbir şey çıkmadıysa boş klasörü bırakma
    if (list_only) printf("%d dosya, %d klasör, %lu bayt\n", nfiles, ndirs, (unsigned long)nbytes);
    else if (ok || nfiles)
        printf("açıldı: %d dosya, %d klasör, %lu bayt -> %s (%lu ms)%s\n", nfiles, ndirs, (unsigned long)nbytes, dest,
               (unsigned long)(uptime_ms() - t0), nskipped ? " — bazı girdiler atlandı" : "");
    if (shortened && !list_only) printf("not: 63 bayttan uzun %d ad kısaltıldı (sonu ~)\n", shortened);
    return !ok || bad;
}
