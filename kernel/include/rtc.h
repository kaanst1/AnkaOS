#pragma once
#include <stdint.h>

struct rtc_time {
    uint16_t year;
    uint8_t month, day, hour, minute, second;
};

// CMOS gerçek zamanlı saatinden okur (QEMU'da -rtc base=localtime ile yerel saat).
void rtc_read(struct rtc_time *t);

// Unix zamanı (1970'ten beri saniye) <-> takvim. Saat dilimi yok: RTC yerel saati olduğu gibi kullanılır.
uint64_t rtc_to_unix(const struct rtc_time *t);
void rtc_from_unix(uint64_t secs, struct rtc_time *t);
