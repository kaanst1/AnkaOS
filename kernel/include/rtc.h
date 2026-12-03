#pragma once
#include <stdint.h>

struct rtc_time {
    uint16_t year;
    uint8_t month, day, hour, minute, second;
};

// CMOS gerçek zamanlı saatinden okur (QEMU'da -rtc base=localtime ile yerel saat).
void rtc_read(struct rtc_time *t);
