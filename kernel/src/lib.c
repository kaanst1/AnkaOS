// GCC freestanding modda bile bu dört fonksiyonu çağırabilir; libc olmadığı için biz sağlıyoruz.
// memcpy/memset, hizalı durumda 8'er bayt kopyalar (compositor büyük blokları sık kopyalıyor).
#include <stddef.h>
#include <stdint.h>

void *memcpy(void *restrict dest, const void *restrict src, size_t n) {
    uint8_t *d = dest;
    const uint8_t *s = src;
    if ((((uintptr_t)d | (uintptr_t)s) & 7) == 0) {
        uint64_t *d8 = (uint64_t *)d;
        const uint64_t *s8 = (const uint64_t *)s;
        for (; n >= 8; n -= 8) *d8++ = *s8++;
        d = (uint8_t *)d8;
        s = (const uint8_t *)s8;
    }
    while (n--) *d++ = *s++;
    return dest;
}

void *memset(void *s, int c, size_t n) {
    uint8_t *p = s;
    if (((uintptr_t)p & 7) == 0) {
        uint64_t v = (uint8_t)c;
        v |= v << 8; v |= v << 16; v |= v << 32;
        uint64_t *p8 = (uint64_t *)p;
        for (; n >= 8; n -= 8) *p8++ = v;
        p = (uint8_t *)p8;
    }
    while (n--) *p++ = (uint8_t)c;
    return s;
}

void *memmove(void *dest, const void *src, size_t n) {
    uint8_t *d = dest;
    const uint8_t *s = src;
    if (s > d) {
        for (size_t i = 0; i < n; i++) d[i] = s[i];
    } else if (s < d) {
        for (size_t i = n; i > 0; i--) d[i - 1] = s[i - 1];
    }
    return dest;
}

int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *p = a, *q = b;
    for (size_t i = 0; i < n; i++) {
        if (p[i] != q[i]) return p[i] < q[i] ? -1 : 1;
    }
    return 0;
}
