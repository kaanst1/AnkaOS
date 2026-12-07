// memcpy/memset/memmove gövdeleri: kernel (lib.c) ve kullanıcı kütüphanesi (anka.c) ortak kullanır.
// 8'er bayt (rep movsq/stosq) + kalan baytlar. QEMU ölçümü (16 MiB): bayt döngüsü 281 ms,
// rep movsb 23 ms, rep movsq 3 ms; hizasız adreste de çalışır (x86 hizasız erişime izin verir).
#ifndef MEMOPS_H
#define MEMOPS_H
#include <stddef.h>
#include <stdint.h>

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);
void *memmove(void *dest, const void *src, size_t n);

static inline void *memops_copy(void *dest, const void *src, size_t n) {
    void *d = dest;
    size_t q = n >> 3, r = n & 7;
    __asm__ volatile ("rep movsq" : "+D"(d), "+S"(src), "+c"(q) :: "memory");
    __asm__ volatile ("rep movsb" : "+D"(d), "+S"(src), "+c"(r) :: "memory");
    return dest;
}

static inline void *memops_set(void *dest, int c, size_t n) {
    void *d = dest;
    uint64_t v = (uint8_t)c;
    v *= 0x0101010101010101ULL;
    size_t q = n >> 3, r = n & 7;
    __asm__ volatile ("rep stosq" : "+D"(d), "+c"(q) : "a"(v) : "memory");
    __asm__ volatile ("rep stosb" : "+D"(d), "+c"(r) : "a"(v) : "memory");
    return dest;
}

static inline void *memops_move(void *dest, const void *src, size_t n) {
    uint8_t *d = dest;
    const uint8_t *s = src;
    if (d == s || !n) return dest;
    // İleri kopya, hedef kaynaktan öndeyse çakışmada da doğru (her okuma, yazılmamış yerden)
    if (d < s || d >= s + n) return memops_copy(dest, src, n);
    // Geriye: sondan 8'er bayt
    size_t i = n;
    while (i >= 8) { i -= 8; uint64_t v; __builtin_memcpy(&v, s + i, 8); __builtin_memcpy(d + i, &v, 8); }
    while (i) { i--; d[i] = s[i]; }
    return dest;
}
#endif
