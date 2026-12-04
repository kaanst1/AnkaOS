// bul: stdin'de verilen metni içeren satırları gösterir, eşleşmeyi renklendirir (grep gibi).
// Örnek: ls /bin | bul a        ag | bul IP
#include "anka.h"

static char *line;
static size_t len, cap;

static void flush_line(const char *needle) {
    line[len] = '\0';
    size_t nl = strlen(needle);
    const char *p = line;
    bool found = false;
    for (const char *q = line; *q; q++) if (!strncmp(q, needle, nl)) { found = true; break; }
    if (found) {
        for (const char *q = line; *q; ) {
            if (!strncmp(q, needle, nl)) {
                write(p, (size_t)(q - p));
                set_color(RENK_TURUNCU); write(q, nl); set_color(RENK_NORMAL);
                q += nl;
                p = q;
            } else q++;
        }
        printf("%s\n", p);
    }
    len = 0;
}

int main(int argc, char **argv) {
    if (argc < 2) { eprintf("Kullanım: komut | bul metin\n"); return 1; }
    cap = 4096;
    line = malloc(cap);
    char buf[1024];
    long n;
    while ((n = read_stdin(buf, sizeof buf)) > 0) {
        for (long i = 0; i < n; i++) {
            if (buf[i] == '\n') { flush_line(argv[1]); continue; }
            if (len + 2 >= cap) { cap *= 2; line = realloc(line, cap); }
            line[len++] = buf[i];
        }
    }
    if (len) flush_line(argv[1]);
    return 0;
}
