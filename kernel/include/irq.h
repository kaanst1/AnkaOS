#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "idt.h"

// Donanım kesmeleri (ISA IRQ 0-15) IDT'de 32-47 vektörlerine gelir;
// CPU exception'larıyla (0-31) çakışmasınlar diye.
#define IRQ_BASE_VECTOR     32
#define IRQ_SPURIOUS_VECTOR 0xFF
#define IRQ_TIMER    0
#define IRQ_KEYBOARD 1

typedef void (*irq_handler_t)(struct interrupt_frame *frame);

// rsdp: Limine'nin ACPI RSDP işaretçisi. APIC kurulabildiyse true, yoksa PIC'e döner.
bool irq_init(void *rsdp);
void irq_register(uint8_t irq, irq_handler_t handler);
void irq_dispatch(struct interrupt_frame *frame); // idt.c çağırır

struct irq_info {
    bool apic;
    int cpu_count, ioapic_count;
    uint64_t lapic_phys;
    uint32_t timer_gsi;
};
void irq_info(struct irq_info *out);

// SMP: Local APIC
#define IPI_VECTOR 0xF0
bool lapic_ready(void);
void lapic_eoi(void);
uint32_t lapic_id(void);
void lapic_send_ipi(uint32_t apic_id, uint8_t vector);
void lapic_send_ipi_others(uint8_t vector);
void lapic_init_ap(void);

static inline void irq_enable(void)  { __asm__ volatile ("sti"); }
static inline void irq_disable(void) { __asm__ volatile ("cli"); }

// Kesmeleri kapatır, önceki durumu döner (irq_restore ile geri yüklenir)
static inline uint64_t irq_save(void) {
    uint64_t flags;
    __asm__ volatile ("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    return flags;
}
static inline void irq_restore(uint64_t flags) {
    if (flags & 0x200) __asm__ volatile ("sti" : : : "memory");
}

// Boşta bekleme: zamanlayıcı çalışıyorsa CPU'yu diğer görevlere bırakır, yoksa
// bir sonraki kesmeye kadar uyur. (sched.c)
void cpu_idle(void);
