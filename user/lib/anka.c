// AnkaOS kullanıcı kütüphanesi.
#include "anka.h"
#include "format.h"   // kernel ile ortak printf biçimlendiricisi (kernel/src/format.c)

void exit(int code) { syscall1(SYS_EXIT, code); for (;;) {} }
long write(const char *s, size_t len) { return syscall3(SYS_WRITE, (long)s, (long)len, 0); }
uint32_t read_key(void) { return (uint32_t)syscall0(SYS_READ_KEY); }
bool key_ready(void) { return syscall0(SYS_KEY_READY) != 0; }
void sleep_ms(uint64_t ms) { syscall1(SYS_SLEEP, (long)ms); }
uint64_t uptime_ms(void) { return (uint64_t)syscall0(SYS_UPTIME); }
long getpid(void) { return syscall0(SYS_GETPID); }
long file_read(const char *p, void *b, size_t m) { return syscall3(SYS_FILE_READ, (long)p, (long)b, (long)m); }
long file_write(const char *p, const void *d, size_t n, bool a) {
    return syscall4(SYS_FILE_WRITE, (long)p, (long)d, (long)n, a);
}
void sysinfo(struct anka_sysinfo *o) { syscall1(SYS_SYSINFO, (long)o); }
void set_color(uint32_t rgb) { syscall1(SYS_SET_COLOR, (long)rgb); }
void get_time(struct anka_time *o) { syscall1(SYS_TIME, (long)o); }

size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}
void *memcpy(void *d, const void *s, size_t n) {
    for (size_t i = 0; i < n; i++) ((char *)d)[i] = ((const char *)s)[i];
    return d;
}
void *memset(void *d, int c, size_t n) {
    for (size_t i = 0; i < n; i++) ((char *)d)[i] = (char)c;
    return d;
}
int atoi(const char *s) {
    int v = 0, neg = 0;
    if (*s == '-') { neg = 1; s++; }
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return neg ? -v : v;
}
void puts(const char *s) { write(s, strlen(s)); write("\n", 1); }

int printf(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = kvsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    write(buf, strlen(buf));
    return n;
}

int snprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = kvsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}

static uint32_t rng = 2463534242u;
void srand(uint32_t seed) { rng = seed ? seed : 1; }
uint32_t rand(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
