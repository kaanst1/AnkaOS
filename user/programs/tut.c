// tut: sistem panosu (Düzenle, Börü ve kabuktaki Ctrl+C / Ctrl+V ile ortak).
//   komut | tut        girişi panoya koyar
//   tut kelime...      kelimeleri panoya koyar
//   tut                panodakini yazar (boşsa hiçbir şey)
//   tut -s             panoyu boşaltır
#include "anka.h"

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "-s")) return clip_set("", 0) < 0;
    if (argc > 1) {
        char buf[4096];
        size_t o = 0;
        for (int i = 1; i < argc; i++)
            o += (size_t)snprintf(buf + o, sizeof buf - o, "%s%s", i > 1 ? " " : "", argv[i]);
        if (o >= sizeof buf) o = sizeof buf - 1;
        return clip_set(buf, o) < 0;
    }
    if (!stdin_is_tty()) {                      // boru ya da < dosya: tümünü al
        size_t cap = 65536, len = 0;
        char *b = malloc(cap);
        long n;
        while (b && (n = read(-1, b + len, cap - len, false)) > 0) {
            len += (size_t)n;
            if (len == cap) {
                if (cap >= (1u << 20)) { eprintf("tut: en fazla 1 MiB alınır\n"); break; }
                char *nb = realloc(b, cap * 2);
                if (!nb) break;
                b = nb;
                cap *= 2;
            }
        }
        if (!b) { eprintf("tut: bellek yetersiz\n"); return 1; }
        long r = clip_set(b, len > (1u << 20) ? (1u << 20) : len);
        free(b);
        if (r < 0) { eprintf("tut: panoya yazılamadı\n"); return 1; }
        return 0;
    }
    size_t n;
    char *c = clip_get(&n);
    if (!c) return 0;
    write(c, n);
    if (n && c[n - 1] != '\n') write("\n", 1);
    free(c);
    return 0;
}
