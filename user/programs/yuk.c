// İşlemci yükü testi: asal sayıları deneme bölmesiyle sayar (sadece hesaplama, sistem çağrısı yok).
// Birden fazla kopya aynı anda farklı çekirdeklerde çalışır:  yuk & yuk & yuk & yuk
#include "anka.h"

int main(int argc, char **argv) {
    uint32_t limit = argc > 1 ? (uint32_t)atoi(argv[1]) : 1500000;
    uint64_t start = uptime_ms();
    uint32_t count = limit >= 2 ? 1 : 0;
    for (uint32_t n = 3; n <= limit; n += 2) {
        bool prime = true;
        for (uint32_t d = 3; d * d <= n; d += 2)
            if (n % d == 0) { prime = false; break; }
        if (prime) count++;
    }
    printf("yuk #%ld: %u asal (%u'e kadar), %lu ms\n", getpid(), count, limit, uptime_ms() - start);
    return 0;
}
