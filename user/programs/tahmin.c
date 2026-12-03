// Sayı tahmin oyunu: klavyeden girdi okuma (read_key sistem çağrısı).
#include "anka.h"

static int read_number(void) {
    char buf[8];
    int n = 0;
    for (;;) {
        uint32_t k = read_key();
        if (k == 3) { printf("^C\n"); exit(130); }
        if (k == '\n' && n > 0) { write("\n", 1); break; }
        if (k == '\b' && n > 0) { n--; write("\b", 1); continue; }
        if (k >= '0' && k <= '9' && n < 6) { buf[n++] = (char)k; write((char *)&buf[n - 1], 1); }
    }
    buf[n] = '\0';
    return atoi(buf);
}

int main(void) {
    srand((uint32_t)uptime_ms() * 2654435761u);
    int target = (int)(rand() % 100) + 1, tries = 0;
    set_color(RENK_TURUNCU);
    printf("1 ile 100 arasında bir sayı tuttum. Bil bakalım!\n");
    set_color(RENK_NORMAL);
    for (;;) {
        printf("tahmin> ");
        int g = read_number();
        tries++;
        if (g < target) printf("  Daha büyük.\n");
        else if (g > target) printf("  Daha küçük.\n");
        else {
            set_color(RENK_YESIL);
            printf("  Bildin! %d denemede buldun.\n", tries);
            set_color(RENK_NORMAL);
            return 0;
        }
    }
}
