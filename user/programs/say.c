// say: stdin'deki satır, kelime ve bayt sayısı (Unix'teki wc gibi). Örnek: cat dosya | say
#include "anka.h"

int main(void) {
    char buf[1024];
    long n;
    uint64_t lines = 0, words = 0, bytes = 0, chars = 0;
    bool in_word = false;
    while ((n = read_stdin(buf, sizeof buf)) > 0) {
        for (long i = 0; i < n; i++) {
            unsigned char c = (unsigned char)buf[i];
            bytes++;
            if ((c & 0xC0) != 0x80) chars++;
            if (c == '\n') lines++;
            bool space = c == ' ' || c == '\n' || c == '\t' || c == '\r';
            if (!space && !in_word) words++;
            in_word = !space;
        }
    }
    printf("%lu satır, %lu kelime, %lu karakter (%lu bayt)\n", lines, words, chars, bytes);
    return 0;
}
