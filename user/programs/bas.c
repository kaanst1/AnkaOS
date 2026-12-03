// bas: stdin'in ilk N satırı (head gibi; varsayılan 10). Sonra çıkar: borunun öncesi E_BORU alır.
#include "anka.h"

int main(int argc, char **argv) {
    int want = argc > 1 ? atoi(argv[1]) : 10, lines = 0;
    if (want <= 0) return 0;
    char buf[512];
    long n;
    while ((n = read_stdin(buf, sizeof buf)) > 0) {
        for (long i = 0; i < n; i++) {
            write(&buf[i], 1);
            if (buf[i] == '\n' && ++lines >= want) return 0;
        }
    }
    return 0;
}
