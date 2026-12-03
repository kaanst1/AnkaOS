#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "idt.h"

// --- 8259 PIC ---------------------------------------------------------------
// Donanım kesmeleri (IRQ 0-15) IDT'de 32-47 vektörlerine yeniden eşlenir;
// aksi halde CPU exception'larıyla (0-31) çakışırlar.
#define IRQ_BASE_VECTOR 32
#define IRQ_TIMER    0
#define IRQ_KEYBOARD 1

typedef void (*irq_handler_t)(struct interrupt_frame *frame);

void pic_init(void);
void pic_unmask(uint8_t irq);
void pic_mask(uint8_t irq);
void pic_eoi(uint8_t irq);
bool pic_is_spurious(uint8_t irq);

void irq_register(uint8_t irq, irq_handler_t handler);
void irq_dispatch(struct interrupt_frame *frame); // idt.c çağırır

static inline void irq_enable(void)  { __asm__ volatile ("sti"); }
static inline void irq_disable(void) { __asm__ volatile ("cli"); }

// Kesmeleri açıp bir sonraki kesmeye kadar uyur (boşta CPU yakmamak için).
static inline void cpu_idle(void) { __asm__ volatile ("sti; hlt"); }
