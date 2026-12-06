// tekil: art arda tekrarlanan satırları teke indirir (uniq gibi; önce sirala ile sıralanır).
//   sirala < liste | tekil -c     her satır kaç kez geçiyor
//   -c: başına sayı, -d: sadece tekrarlananlar, -u: sadece bir kez geçenler
// Dosya verilmezse stdin okunur.
#include "anka.h"

static bool count, only_dup, only_uniq;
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

static void emit(const char *s, size_t n, long times) {
    if ((only_dup && times < 2) || (only_uniq && times > 1)) return;
    if (count) { char num[24]; int k = snprintf(num, sizeof num, "%7ld ", times); put(num, (size_t)k); }
    put(s, n);
    put("\n", 1);
    if (olen > 8192) { write(out, olen); olen = 0; }
}

int main(int argc, char **argv) {
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++)
        for (const char *f = argv[i] + 1; *f; f++) {
            if (*f == 'c') count = true;
            else if (*f == 'd') only_dup = true;
            else if (*f == 'u') only_uniq = true;
            else { eprintf("Kullanım: tekil [-c] [-d|-u] [dosya...]  (art arda aynı satırları teke indirir)\n"); return 2; }
        }
    if (i == argc && stdin_is_tty()) { eprintf("Kullanım: komut | tekil [-c] [-d|-u]  ya da  tekil dosya\n"); return 2; }
    // Önceki satır dosyalar arasında da sürer (hepsi tek giriş gibi)
    char *prev = NULL;
    size_t plen = 0;
    long times = 0;
    char *keep = NULL;                // prev'in gösterdiği tampon (sonraki dosyada serbest bırakılır)
    int code = 0;
    for (int f = i; f < argc || f == i; f++) {
        const char *path = f < argc ? argv[f] : NULL;
        size_t len;
        long err;
        char *b = read_all(path, &len, &err);
        if (!b) { eprintf("tekil: %s: %s\n", path ? path : "stdin", strerror(err)); code = 1; if (f >= argc) break; continue; }
        for (size_t p = 0; p < len; ) {
            char *e = memchr(b + p, '\n', len - p);
            size_t l = e ? (size_t)(e - (b + p)) : len - p;
            if (times && l == plen && !memcmp(prev, b + p, l)) times++;
            else {
                if (times) emit(prev, plen, times);
                prev = b + p;
                plen = l;
                times = 1;
            }
            p += l + 1;
        }
        // prev bu tamponu gösteriyor olabilir: kopyala
        if (times) {
            char *c = malloc(plen + 1);
            if (c) { memcpy(c, prev, plen); prev = c; }
        }
        free(keep);
        keep = times ? prev : NULL;
        free(b);
        if (f >= argc) break;
    }
    if (times) emit(prev, plen, times);
    if (olen) write(out, olen);
    return code;
}
