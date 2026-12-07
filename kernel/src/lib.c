// GCC freestanding modda bile bu dört fonksiyonu çağırabilir; libc olmadığı için biz sağlıyoruz.
// memcpy/memset/memmove: memops.h (8'er bayt; compositor büyük blokları sık kopyalıyor).
#include <stddef.h>
#include <stdint.h>
#include "memops.h"

void *memcpy(void *restrict dest, const void *restrict src, size_t n) { return memops_copy(dest, src, n); }
void *memset(void *s, int c, size_t n) { return memops_set(s, c, n); }
void *memmove(void *dest, const void *src, size_t n) { return memops_move(dest, src, n); }

int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *p = a, *q = b;
    for (size_t i = 0; i < n; i++) {
        if (p[i] != q[i]) return p[i] < q[i] ? -1 : 1;
    }
    return 0;
}
