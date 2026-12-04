// Kasıtlı olarak kuralları çiğneyen program: işletim sistemi çökmemeli, sadece bu program
// sonlandırılmalı. Kullanım: hata oku|yaz|null|cli|syscall|sonsuz
#include "anka.h"

int main(int argc, char **argv) {
    const char *m = argc > 1 ? argv[1] : "";
    if (!strcmp(m, "oku")) {
        printf("Kernel belleğini okumaya çalışıyorum (0xFFFFFFFF80000000)...\n");
        volatile uint64_t *k = (uint64_t *)0xFFFFFFFF80000000ULL;
        printf("okudum: %lx (bunu görmemelisin!)\n", *k);
    } else if (!strcmp(m, "yaz")) {
        printf("Kernel heap'ine yazmaya çalışıyorum (0xFFFFA00000000000)...\n");
        *(volatile uint64_t *)0xFFFFA00000000000ULL = 0xDEAD;
    } else if (!strcmp(m, "null")) {
        printf("Boş işaretçiye yazıyorum...\n");
        *(volatile int *)0 = 42;
    } else if (!strcmp(m, "cli")) {
        printf("Yetkili komut (cli: kesmeleri kapat) çalıştırmaya çalışıyorum...\n");
        __asm__ volatile ("cli");
    } else if (!strcmp(m, "syscall")) {
        printf("Kernel'e, ekrana kernel adresindeki metni yazdırmasını söylüyorum...\n");
        long r = write((const char *)0xFFFFFFFF80000000ULL, 64);
        printf("Kernel reddetti: dönüş değeri %ld (EFAULT = -14)\n", r);
        return 0;
    } else if (!strcmp(m, "sonsuz")) {
        printf("Sonsuz döngüye giriyorum, sistem çağrısı da yapmıyorum. Ctrl+C ile durdur.\n");
        for (;;) __asm__ volatile ("" ::: "memory");   // derleyici döngüyü silmesin
    } else {
        eprintf("Kullanım: hata oku|yaz|null|cli|syscall|sonsuz\n");
        return 1;
    }
    printf("Bu satıra hiç gelinmemeli!\n");
    return 1;
}
