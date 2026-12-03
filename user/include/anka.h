// AnkaOS kullanıcı kütüphanesi: sistem çağrıları ve küçük bir libc.
// Sistem çağrısı numaraları kernel/include/syscall.h ile aynı olmalı.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdarg.h>

#define SYS_EXIT        0
#define SYS_WRITE       1
#define SYS_READ_KEY    2
#define SYS_SLEEP       3
#define SYS_UPTIME      4
#define SYS_GETPID      5
#define SYS_FILE_READ   6
#define SYS_FILE_WRITE  7
#define SYS_SYSINFO     8
#define SYS_SET_COLOR   9
#define SYS_TIME        10
#define SYS_KEY_READY   11

static inline long syscall4(long n, long a, long b, long c, long d) {
    long r;
    register long r10 __asm__("r10") = d;
    __asm__ volatile ("int $0x80" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10) : "memory");
    return r;
}
static inline long syscall0(long n) { return syscall4(n, 0, 0, 0, 0); }
static inline long syscall1(long n, long a) { return syscall4(n, a, 0, 0, 0); }
static inline long syscall3(long n, long a, long b, long c) { return syscall4(n, a, b, c, 0); }

struct anka_sysinfo {
    uint64_t mem_total, mem_used;
    uint64_t uptime_ms;
    uint64_t tasks;
    char version[16];
};

struct anka_time {
    uint16_t year;
    uint8_t month, day, hour, minute, second, reserved;
};

// Sistem çağrıları
__attribute__((noreturn)) void exit(int code);
long write(const char *s, size_t len);
uint32_t read_key(void);                  // Unicode tuş; bekler. Ctrl+C = 3
bool key_ready(void);
void sleep_ms(uint64_t ms);
uint64_t uptime_ms(void);
long getpid(void);
long file_read(const char *path, void *buf, size_t max);              // okunan bayt ya da < 0
long file_write(const char *path, const void *data, size_t len, bool append);
void sysinfo(struct anka_sysinfo *out);
void set_color(uint32_t rgb);
void get_time(struct anka_time *out);

// libc
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
void *memcpy(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
int atoi(const char *s);
void puts(const char *s);                 // sonuna satır sonu ekler
int printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int snprintf(char *buf, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
uint32_t rand(void);
void srand(uint32_t seed);

// Renkler
#define RENK_NORMAL  0xE0DED4
#define RENK_TURUNCU 0xF48C06
#define RENK_YESIL   0x06D6A0
#define RENK_KIRMIZI 0xEF476F
#define RENK_MAVI    0x4CC9F0
#define RENK_SOLUK   0x8D8B85
#define RENK_SARI    0xFFD166
