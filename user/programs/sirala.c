// sirala: stdin'deki satırları alfabetik sıralar (sort gibi). -r: ters sıra.
#include "anka.h"

int main(int argc, char **argv) {
    bool rev = argc > 1 && !strcmp(argv[1], "-r");
    size_t cap = 8192, len = 0;
    char *all = malloc(cap);
    char buf[1024];
    long n;
    while ((n = read_stdin(buf, sizeof buf)) > 0) {
        if (len + (size_t)n + 1 > cap) { while (len + (size_t)n + 1 > cap) cap *= 2; all = realloc(all, cap); }
        memcpy(all + len, buf, (size_t)n);
        len += (size_t)n;
    }
    if (!len) return 0;
    if (all[len - 1] != '\n') all[len++] = '\n';
    all[len] = '\0';
    size_t count = 0;
    for (size_t i = 0; i < len; i++) if (all[i] == '\n') count++;
    char **lines = malloc(count * sizeof *lines);
    size_t k = 0;
    for (char *p = all; *p; ) {
        lines[k++] = p;
        char *e = strchr(p, '\n');
        *e = '\0';
        p = e + 1;
    }
    for (size_t i = 1; i < count; i++) {           // ekleme sıralaması
        char *x = lines[i];
        size_t j = i;
        while (j > 0 && (rev ? strcmp(lines[j - 1], x) < 0 : strcmp(lines[j - 1], x) > 0)) { lines[j] = lines[j - 1]; j--; }
        lines[j] = x;
    }
    for (size_t i = 0; i < count; i++) printf("%s\n", lines[i]);
    return 0;
}
