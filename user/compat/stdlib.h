// GCC'nin intrinsic başlığı (mm_malloc.h) için bildirimler. BearSSL'de SSE/AES-NI kodu kapalı olduğundan
// bu fonksiyonlar hiç çağrılmaz.
#pragma once
#include <stddef.h>
void *malloc(size_t n);
void free(void *p);
int posix_memalign(void **p, size_t align, size_t size);
