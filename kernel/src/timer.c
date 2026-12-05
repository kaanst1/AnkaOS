// PIT (Programmable Interval Timer, 8253/8254): saniyede TIMER_HZ kez IRQ0 üretir.
#include "timer.h"
#include "irq.h"
#include "io.h"
#include "sched.h"
#include "smp.h"
#include "serial.h"

#define PIT_BASE_HZ 1193182
#define PIT_CH0     0x40
#define PIT_CMD     0x43

static volatile uint64_t ticks;

// Çekirdek kilidi alınmadan çalışır: kilidi tutan işlemci zamanın ilerlemesini bekliyor olabilir
static void timer_irq(struct interrupt_frame *frame) {
    ticks++;
    serial_tick();          // seri konsolda bekleyen tek başına Esc
    smp_broadcast_tick();   // yardımcı işlemcilere de tick (onların zaman dilimi için)
    sched_tick(frame);      // zaman dilimi dolduysa başka göreve geç
}

void timer_init(void) {
    uint16_t divisor = PIT_BASE_HZ / TIMER_HZ;
    outb(PIT_CMD, 0x36);                    // kanal 0, lo/hi byte, mod 3 (kare dalga)
    outb(PIT_CH0, divisor & 0xFF);
    outb(PIT_CH0, (divisor >> 8) & 0xFF);
    irq_register(IRQ_TIMER, timer_irq);
}

uint64_t timer_ticks(void) { return ticks; }

void timer_sleep_ms(uint64_t ms) { task_sleep_ms(ms); }
