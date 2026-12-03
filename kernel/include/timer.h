#pragma once
#include <stdint.h>

#define TIMER_HZ 1000

void timer_init(void);
uint64_t timer_ticks(void);        // açılıştan beri geçen tick (1 tick = 1 ms)
void timer_sleep_ms(uint64_t ms);
