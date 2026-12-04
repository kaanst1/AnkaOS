// CMOS RTC (Real-Time Clock): anakarttaki pille çalışan saat.
#include <stdbool.h>
#include "rtc.h"
#include "io.h"
#include "irq.h"
#include "settings.h"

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
    int off = settings_clock_offset_min();      // ayar: saat farkı (RTC UTC tutuyorsa vb.)
    if (off) rtc_from_unix((uint64_t)((int64_t)rtc_to_unix(&b) + (int64_t)off * 60), &b);
    *t = b;
}

// Gün sayısı <-> tarih (Howard Hinnant'ın "days_from_civil" algoritması)
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

uint64_t rtc_to_unix(const struct rtc_time *t) {
    int64_t days = days_from_civil(t->year, t->month, t->day);
    return (uint64_t)(days * 86400 + t->hour * 3600 + t->minute * 60 + t->second);
}

void rtc_from_unix(uint64_t secs, struct rtc_time *t) {
    int64_t z = (int64_t)(secs / 86400) + 719468;
    uint64_t rem = secs % 86400;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned d = doy - (153 * mp + 2) / 5 + 1;
    unsigned m = mp < 10 ? mp + 3 : mp - 9;
    t->year = (uint16_t)(yoe + era * 400 + (m <= 2));
    t->month = (uint8_t)m;
    t->day = (uint8_t)d;
    t->hour = (uint8_t)(rem / 3600);
    t->minute = (uint8_t)(rem / 60 % 60);
    t->second = (uint8_t)(rem % 60);
}
