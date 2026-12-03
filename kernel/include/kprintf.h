#pragma once
#include <stdarg.h>
#include <stddef.h>

#include "format.h"

// Hem seri porta hem ekrandaki konsola yazar.
int kprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// Renkli log yardımcıları: "[ OK ]", "[UYARI]", "[HATA]" önekleriyle.
void klog_ok(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void klog_warn(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void klog_err(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void kputs(const char *str);   // uzunluk sınırsız ham metin (ekran + seri)
#include <stdbool.h>
extern bool (*kprintf_redirect)(const char *s);   // true dönerse ekrana yazılmaz
