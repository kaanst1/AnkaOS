// CMOS RTC (Real-Time Clock): anakarttaki pille çalışan saat.
#include <stdbool.h>
#include "rtc.h"
#include "io.h"
#include "irq.h"

#define CMOS_ADDR 0x70
#define CMOS_DATA 0x71

static uint8_t cmos(uint8_t reg) {
    outb(CMOS_ADDR, reg | 0x80); // bit 7: NMI kapalı kalsın
    return inb(CMOS_DATA);
}

static bool updating(void) { return cmos(0x0A) & 0x80; }

static void read_raw(struct rtc_time *t) {
    while (updating()) { }
    t->second = cmos(0x00);
    t->minute = cmos(0x02);
    t->hour   = cmos(0x04);
    t->day    = cmos(0x07);
    t->month  = cmos(0x08);
    t->year   = cmos(0x09);
}

static uint8_t bcd(uint8_t v) { return (uint8_t)((v & 0x0F) + (v >> 4) * 10); }

void rtc_read(struct rtc_time *t) {
    // Saat okuma sırasında güncellenebilir: iki ardışık okuma aynı olana kadar tekrarla
    // Seç-oku port protokolü yarıda kesilmesin (UI saati ve dosya sistemi aynı anda okuyabilir)
    uint64_t f = irq_save();
    struct rtc_time a, b;
    read_raw(&b);
    do {
        a = b;
        read_raw(&b);
    } while (a.second != b.second || a.minute != b.minute || a.hour != b.hour ||
             a.day != b.day || a.month != b.month || a.year != b.year);

    uint8_t status_b = cmos(0x0B);
    irq_restore(f);
    bool pm = b.hour & 0x80;
    b.hour &= 0x7F;
    if (!(status_b & 0x04)) { // BCD kodlu
        b.second = bcd(b.second);
        b.minute = bcd(b.minute);
        b.hour   = bcd(b.hour);
        b.day    = bcd(b.day);
        b.month  = bcd(b.month);
        b.year   = bcd((uint8_t)b.year);
    }
    if (!(status_b & 0x02)) b.hour = (uint8_t)(b.hour % 12 + (pm ? 12 : 0)); // 12 saat modu (12 AM = 0)
    b.year += 2000;
    *t = b;
}
