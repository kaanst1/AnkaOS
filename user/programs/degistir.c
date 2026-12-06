// degistir: satırlardaki metni başka bir metinle değiştirir (sed 's/eski/yeni/g' gibi, düz metinle).
//   degistir elma armut liste.txt    bütün "elma"lar "armut" olur
//   ls | degistir -1 . _              her satırda sadece ilk "."
//   -1: satır başına sadece ilk eşleşme, -s: sadece değişen satırları yaz
// Dosya verilmezse stdin okunur.
#include "anka.h"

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

int main(int argc, char **argv) {
    bool first_only = false, changed_only = false;
    int i = 1;
    for (; i + 2 < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "-1")) first_only = true;
        else if (!strcmp(argv[i], "-s")) changed_only = true;
        else if (!strcmp(argv[i], "--")) { i++; break; }
        else break;                                     // "-x" eski metin olabilir (en az iki kelime kalmalı)
    }
    if (argc - i < 2) {
        eprintf("Kullanım: degistir [-1] [-s] eski yeni [dosya...]   örnek: degistir elma armut liste.txt\n");
        return 2;
    }
    const char *old = argv[i], *new = argv[i + 1];
    size_t ol = strlen(old), nl = strlen(new);
    if (!ol) { eprintf("degistir: eski metin boş olamaz\n"); return 2; }
    int first = i + 2;
    if (first == argc && stdin_is_tty()) { eprintf("Kullanım: komut | degistir eski yeni  ya da  degistir eski yeni dosya\n"); return 2; }
    int code = 0;
    for (int f = first; f < argc || f == first; f++) {
        const char *path = f < argc ? argv[f] : NULL;
        size_t len;
        long err;
        char *b = read_all(path, &len, &err);
        if (!b) { eprintf("degistir: %s: %s\n", path ? path : "stdin", strerror(err)); code = 2; if (f >= argc) break; continue; }
        for (size_t p = 0; p < len; ) {
            char *e = memchr(b + p, '\n', len - p);
            size_t l = e ? (size_t)(e - (b + p)) : len - p;
            const char *s = b + p;
            size_t mark = olen;
            long hits = 0;
            for (size_t k = 0; k < l; ) {
                if (k + ol <= l && !memcmp(s + k, old, ol) && !(first_only && hits)) {
                    put(new, nl);
                    k += ol;
                    hits++;
                } else put(s + k++, 1);
            }
            if (changed_only && !hits) olen = mark;
            else if (e || l) put("\n", 1);
            p += l + 1;
            if (olen > 8192) { write(out, olen); olen = 0; }
        }
        free(b);
        if (f >= argc) break;
    }
    if (olen) write(out, olen);
    return code;
}
