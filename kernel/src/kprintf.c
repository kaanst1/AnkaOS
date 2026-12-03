#include <stdint.h>
#include <stdbool.h>
#include "kprintf.h"
#include "serial.h"
#include "console.h"
#include "sched.h"

#define COLOR_OK    0x06D6A0
#define COLOR_WARN  0xFFD166
#define COLOR_ERR   0xEF476F

// Kullanıcı kabuğu bir çekirdek komutunu pipe'a yönlendirilmiş çalıştırırken (kcmd) çıktı oraya gider
bool (*kprintf_redirect)(const char *s);

static void write_both(const char *s) {
    if (kprintf_redirect && kprintf_redirect(s)) return;
    serial_write(s);
    console_write(s);
}

// Uzunluk sınırı olmadan ham UTF-8 metin yazar (kullanıcı programlarının çıktısı için)
void kputs(const char *str) {
    gui_lock();
    write_both(str);
    gui_unlock();
}

static int vkprintf(const char *fmt, va_list ap) {
    char buf[512];
    int r = kvsnprintf(buf, sizeof buf, fmt, ap);
    gui_lock();
    write_both(buf);
    gui_unlock();
    return r;
}

int kprintf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vkprintf(fmt, ap);
    va_end(ap);
    return r;
}

static void vklog(uint32_t color, const char *tag, const char *fmt, va_list ap) {
    gui_lock();   // önek + mesaj + renk tek parça kalsın
    uint32_t old = console_get_color();
    console_set_color(color);
    write_both(tag);
    console_set_color(old);
    write_both(" ");
    vkprintf(fmt, ap);
    write_both("\n");
    gui_unlock();
}

void klog_ok(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vklog(COLOR_OK, "[ OK ]", fmt, ap); va_end(ap);
}
void klog_warn(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vklog(COLOR_WARN, "[UYARI]", fmt, ap); va_end(ap);
}
void klog_err(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vklog(COLOR_ERR, "[HATA]", fmt, ap); va_end(ap);
}
