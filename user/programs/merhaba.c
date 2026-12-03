// İlk kullanıcı programı: ring 3'te çalışır, ekrana sadece sistem çağrısıyla yazabilir.
#include "anka.h"

int main(int argc, char **argv) {
    set_color(RENK_TURUNCU);
    printf("Merhaba! ");
    set_color(RENK_NORMAL);
    printf("Ben kullanıcı modunda (ring 3) çalışan bir programım. Görev numaram #%ld.\n", getpid());
    if (argc > 1) {
        printf("Bana %d argüman verdin:", argc - 1);
        for (int i = 1; i < argc; i++) printf(" [%s]", argv[i]);
        printf("\n");
    }
    return 0;
}
