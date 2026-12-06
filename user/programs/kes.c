// kes: satırlardan alan ya da karakter seçer (cut gibi).
//   kes -d , -f 1,3 dosya    virgülle ayrılmış 1. ve 3. alan
//   ls /bin | kes -c 1-3     ilk 3 karakter (UTF-8: Türkçe harf tek karakter)
// Liste: N, N-M, N-, -M; virgülle birleşir. Ayırıcı varsayılanı sekme; ayırıcısı olmayan satır
// olduğu gibi yazılır (-s: atlanır). Dosya verilmezse stdin okunur.
#include "anka.h"

#define MAX_RANGES 32
static struct { long lo, hi; } ranges[MAX_RANGES];
static int nranges;
static char *out;
static size_t olen, ocap;

static void put(const char *s, size_t n) {
    if (olen + n > ocap) {
        while (olen + n > ocap) ocap = ocap ? ocap * 2 : 4096;
        out = realloc(out, ocap);
    }
    memcpy(out + olen, s, n);
    olen += n;
}

static void flush(void) { if (olen) write(out, olen); olen = 0; }

static bool parse_list(const char *s) {
    while (*s) {
        long lo = 0, hi = 0;
        bool dash = false;
        while (*s >= '0' && *s <= '9') lo = lo * 10 + (*s++ - '0');
        if (*s == '-') {
            dash = true;
            s++;
            while (*s >= '0' && *s <= '9') hi = hi * 10 + (*s++ - '0');
        }
        if (*s && *s != ',') return false;
        if (*s == ',') s++;
        if (!dash) hi = lo;
        if (!lo) { if (!dash) return false; lo = 1; }          // -M
        if (!hi) hi = 0x7fffffff;                                 // N-
        if (lo > hi || nranges == MAX_RANGES) return false;
        ranges[nranges].lo = lo;
        ranges[nranges].hi = hi;
        nranges++;
    }
    return nranges > 0;
}

static bool selected(long i) {
    for (int k = 0; k < nranges; k++) if (i >= ranges[k].lo && i <= ranges[k].hi) return true;
    return false;
}

static bool chars_mode, only_delim;
static const char *delim = "\t";

static void do_line(const char *s, size_t n) {
    if (chars_mode) {
        long idx = 0;
        for (size_t i = 0; i < n; ) {
            size_t j = i + 1;
            while (j < n && ((unsigned char)s[j] & 0xC0) == 0x80) j++;
            if (selected(++idx)) put(s + i, j - i);
            i = j;
        }
        put("\n", 1);
        return;
    }
    size_t dl = strlen(delim);
    bool has = false;
    for (size_t i = 0; i + dl <= n; i++) if (!memcmp(s + i, delim, dl)) { has = true; break; }
    if (!has) {
        if (!only_delim) { put(s, n); put("\n", 1); }
        return;
    }
    long field = 1;
    bool first = true;
    size_t start = 0;
    for (size_t i = 0; i <= n; ) {
        if (i == n || (i + dl <= n && !memcmp(s + i, delim, dl))) {
            if (selected(field)) {
                if (!first) put(delim, dl);
                put(s + start, i - start);
                first = false;
            }
            field++;
            if (i == n) break;
            i += dl;
            start = i;
        } else i++;
    }
    put("\n", 1);
}

static void usage(void) {
    eprintf("Kullanım: kes -f LİSTE [-d ayırıcı] [-s] [dosya...]   ya da   kes -c LİSTE [dosya...]\n"
            "  LİSTE: 2  1,3  2-4  3-  -2      örnek: kes -d : -f 1 /sistem/kullanicilar\n");
}

int main(int argc, char **argv) {
    const char *list = NULL;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        const char *a = argv[i];
        char opt = a[1];
        if (opt == 's' && !a[2]) { only_delim = true; continue; }
        if (opt != 'f' && opt != 'c' && opt != 'd') { usage(); return 2; }
        const char *val = a[2] ? a + 2 : (i + 1 < argc ? argv[++i] : NULL);
        if (!val) { usage(); return 2; }
        if (opt == 'd') {
            if (!*val) { eprintf("kes: ayırıcı boş olamaz\n"); return 2; }
            delim = val;
        } else {
            list = val;
            chars_mode = opt == 'c';
        }
    }
    if (!list) { usage(); return 2; }
    if (!parse_list(list)) { eprintf("kes: geçersiz liste: %s (örnek: 1,3 ya da 2-4)\n", list); return 2; }
    if (i == argc && stdin_is_tty()) { usage(); return 2; }
    int code = 0;
    for (int f = i; f < argc || f == i; f++) {
        const char *path = f < argc ? argv[f] : NULL;
        size_t len;
        long err;
        char *b = read_all(path, &len, &err);
        if (!b) { eprintf("kes: %s: %s\n", path ? path : "stdin", strerror(err)); code = 1; if (f >= argc) break; continue; }
        for (size_t p = 0; p < len; ) {
            char *e = memchr(b + p, '\n', len - p);
            size_t l = e ? (size_t)(e - (b + p)) : len - p;
            do_line(b + p, l);
            p += l + 1;
            if (olen > 8192) flush();
        }
        free(b);
        if (f >= argc) break;
    }
    flush();
    return code;
}
