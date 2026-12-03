#pragma once
#include <stdarg.h>
#include <stddef.h>

// Desteklenen: %d %i %u %x %X %p %s %c %%
// Bayraklar: '-' (sola yasla), '0' (sıfırla doldur), genişlik, uzunluk: l ll z
int kvsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
int ksnprintf(char *buf, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
