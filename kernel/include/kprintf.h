#pragma once
#include <stdarg.h>
#include <stddef.h>

// Desteklenen: %d %i %u %x %X %p %s %c %%
// Bayraklar: '-' (sola yasla), '0' (sıfırla doldur), genişlik, uzunluk: l ll z
int kvsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
int ksnprintf(char *buf, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

// Hem seri porta hem ekrandaki konsola yazar.
int kprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// Renkli log yardımcıları: "[ OK ]", "[UYARI]", "[HATA]" önekleriyle.
void klog_ok(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void klog_warn(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void klog_err(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
