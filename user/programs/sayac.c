// Geri sayım: sleep_ms sistem çağrısı. Çalışırken Ctrl+C ile durdurulabilir.
#include "anka.h"

int main(int argc, char **argv) {
    int n = argc > 1 ? atoi(argv[1]) : 5;
    if (n < 1) n = 1;
    printf("%d saniyeden geri sayıyorum (durdurmak için Ctrl+C)\n", n);
    for (int i = n; i > 0; i--) {
        set_color(i <= 3 ? RENK_SARI : RENK_NORMAL);
        printf("  %d...\n", i);
        sleep_ms(1000);
    }
    set_color(RENK_YESIL);
    printf("  Bitti!\n");
    set_color(RENK_NORMAL);
    return 0;
}
