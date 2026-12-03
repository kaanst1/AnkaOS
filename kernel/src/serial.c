// COM1 seri port: ekran çökse bile log alabildiğimiz en güvenilir kanal.
#include "serial.h"
#include "io.h"

#define COM1 0x3F8

void serial_init(void) {
    outb(COM1 + 1, 0x00); // kesmeleri kapat
    outb(COM1 + 3, 0x80); // DLAB aç (baud bölen ayarı)
    outb(COM1 + 0, 0x03); // 38400 baud
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03); // 8 bit, parite yok, 1 stop bit
    outb(COM1 + 2, 0xC7); // FIFO aç
    outb(COM1 + 4, 0x0B);
}

static void serial_putc(char c) {
    while ((inb(COM1 + 5) & 0x20) == 0) { }
    outb(COM1, (uint8_t)c);
}

void serial_write(const char *s) {
    for (; *s; s++) {
        if (*s == '\n') serial_putc('\r');
        serial_putc(*s);
    }
}

void serial_write_dec(uint64_t n) {
    char buf[21];
    int i = 20;
    buf[i] = '\0';
    if (n == 0) buf[--i] = '0';
    while (n > 0) {
        buf[--i] = (char)('0' + n % 10);
        n /= 10;
    }
    serial_write(&buf[i]);
}

void serial_write_hex(uint64_t n) {
    static const char digits[] = "0123456789abcdef";
    char buf[19];
    buf[0] = '0';
    buf[1] = 'x';
    for (int i = 0; i < 16; i++)
        buf[2 + i] = digits[(n >> (60 - 4 * i)) & 0xF];
    buf[18] = '\0';
    serial_write(buf);
}
