// printf tarzı biçimlendirme. Kernel'e bağımlılığı yok: kullanıcı kütüphanesinde de aynen derlenir.
#include <stdint.h>
#include <stdbool.h>
#include "format.h"

struct out {
    char *buf;
    size_t size;
    size_t len; // yazılmak istenen toplam uzunluk (snprintf semantiği)
};

static void emit(struct out *o, char c) {
    if (o->len + 1 < o->size) o->buf[o->len] = c;
    o->len++;
}

static void emit_padded(struct out *o, const char *s, size_t n, int width, bool left, char pad) {
    int fill = width > (int)n ? width - (int)n : 0;
    if (!left) while (fill-- > 0) emit(o, pad);
    for (size_t i = 0; i < n; i++) emit(o, s[i]);
    if (left) while (fill-- > 0) emit(o, ' ');
}

int kvsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
    struct out o = { buf, size, 0 };

    for (; *fmt; fmt++) {
        if (*fmt != '%') { emit(&o, *fmt); continue; }
        fmt++;

        bool left = false;
        char pad = ' ';
        for (;; fmt++) {
            if (*fmt == '-') left = true;
            else if (*fmt == '0') pad = '0';
            else break;
        }
        int width = 0, prec = -1;              // prec: %.Ns / %.*s (en fazla N bayt)
        if (*fmt == '*') { width = va_arg(ap, int); fmt++; if (width < 0) { left = true; width = -width; } }
        else while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        if (*fmt == '.') {
            fmt++;
            if (*fmt == '*') { prec = va_arg(ap, int); fmt++; }
            else { prec = 0; while (*fmt >= '0' && *fmt <= '9') prec = prec * 10 + (*fmt++ - '0'); }
        }

        int lng = 0; // 0=int, 1=long, 2=long long, 3=size_t
        if (*fmt == 'l') { lng = 1; fmt++; if (*fmt == 'l') { lng = 2; fmt++; } }
        else if (*fmt == 'z') { lng = 3; fmt++; }

        char tmp[24];
        size_t n = 0;
        switch (*fmt) {
        case 'd': case 'i': {
            int64_t v = lng == 0 ? va_arg(ap, int) : lng == 3 ? (int64_t)va_arg(ap, size_t)
                      : lng == 1 ? va_arg(ap, long) : va_arg(ap, long long);
            bool neg = v < 0;
            uint64_t u = neg ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
            do { tmp[sizeof tmp - 1 - n++] = (char)('0' + u % 10); u /= 10; } while (u);
            if (neg) {
                if (pad == '0') { emit(&o, '-'); width--; }
                else tmp[sizeof tmp - 1 - n++] = '-';
            }
            emit_padded(&o, tmp + sizeof tmp - n, n, width, left, pad);
            break;
        }
        case 'u': case 'x': case 'X': case 'p': {
            uint64_t u;
            unsigned base = *fmt == 'u' ? 10 : 16;
            const char *digits = *fmt == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
            if (*fmt == 'p') {
                u = (uint64_t)va_arg(ap, void *);
                emit(&o, '0'); emit(&o, 'x');
                pad = '0'; width = 16;
            } else {
                u = lng == 0 ? va_arg(ap, unsigned) : lng == 3 ? va_arg(ap, size_t)
                  : lng == 1 ? va_arg(ap, unsigned long) : va_arg(ap, unsigned long long);
            }
            do { tmp[sizeof tmp - 1 - n++] = digits[u % base]; u /= base; } while (u);
            emit_padded(&o, tmp + sizeof tmp - n, n, width, left, pad);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            size_t len = 0;
            while ((prec < 0 || len < (size_t)prec) && s[len]) len++;
            emit_padded(&o, s, len, width, left, ' ');
            break;
        }
        case 'c':
            tmp[0] = (char)va_arg(ap, int);
            emit_padded(&o, tmp, 1, width, left, ' ');
            break;
        case '%':
            emit(&o, '%');
            break;
        case '\0':
            fmt--; // biçim dizesi '%' ile bitti
            break;
        default:
            emit(&o, '%');
            emit(&o, *fmt);
            break;
        }
    }

    if (size > 0) buf[o.len < size ? o.len : size - 1] = '\0';
    return (int)o.len;
}

int ksnprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = kvsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return r;
}

