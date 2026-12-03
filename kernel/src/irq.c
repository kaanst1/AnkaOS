// 8259 PIC sürücüsü + IRQ yönlendirme.
#include <stddef.h>
#include "irq.h"
#include "io.h"

#define PIC1_CMD  0x20
#define PIC1_DATA 0x21
#define PIC2_CMD  0xA0
#define PIC2_DATA 0xA1
#define PIC_EOI   0x20

#define IA32_APIC_BASE_MSR 0x1B
#define APIC_GLOBAL_ENABLE (1ULL << 11)

static irq_handler_t handlers[16];

static inline void io_wait(void) { outb(0x80, 0); }

static inline uint64_t rdmsr(uint32_t msr) {
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

static inline void wrmsr(uint32_t msr, uint64_t value) {
    __asm__ volatile ("wrmsr" : : "c"(msr), "a"((uint32_t)value), "d"((uint32_t)(value >> 32)));
}

void pic_init(void) {
    // Limine local APIC'i açık bırakıp PIC'in bağlı olduğu LINT0 hattını maskeliyor;
    // bu haliyle PIC kesmeleri CPU'ya ulaşmaz. Geçici çözüm: local APIC'i tamamen
    // kapatmak, böylece CPU PIC'i eski usul doğrudan dinler.
    // TODO: APIC + IOAPIC'e geçince bu kaldırılacak.
    wrmsr(IA32_APIC_BASE_MSR, rdmsr(IA32_APIC_BASE_MSR) & ~APIC_GLOBAL_ENABLE);

    // ICW1: başlat, ICW4 gelecek
    outb(PIC1_CMD, 0x11); io_wait();
    outb(PIC2_CMD, 0x11); io_wait();
    // ICW2: vektör ofsetleri
    outb(PIC1_DATA, IRQ_BASE_VECTOR);     io_wait();
    outb(PIC2_DATA, IRQ_BASE_VECTOR + 8); io_wait();
    // ICW3: slave PIC, master'ın IRQ2 hattında
    outb(PIC1_DATA, 1 << 2); io_wait();
    outb(PIC2_DATA, 2);      io_wait();
    // ICW4: 8086 modu
    outb(PIC1_DATA, 0x01); io_wait();
    outb(PIC2_DATA, 0x01); io_wait();

    // Hepsini maskele; sürücüler ihtiyaç duydukça açar.
    outb(PIC1_DATA, 0xFF);
    outb(PIC2_DATA, 0xFF);
}

void pic_unmask(uint8_t irq) {
    if (irq >= 8) {
        outb(PIC2_DATA, inb(PIC2_DATA) & ~(1 << (irq - 8)));
        irq = 2; // slave'in sinyalleri master'ın IRQ2'sinden geçer
    }
    outb(PIC1_DATA, inb(PIC1_DATA) & ~(1 << irq));
}

void pic_mask(uint8_t irq) {
    if (irq >= 8) outb(PIC2_DATA, inb(PIC2_DATA) | (1 << (irq - 8)));
    else outb(PIC1_DATA, inb(PIC1_DATA) | (1 << irq));
}

void pic_eoi(uint8_t irq) {
    if (irq >= 8) outb(PIC2_CMD, PIC_EOI);
    outb(PIC1_CMD, PIC_EOI);
}

// IRQ7/IRQ15 elektriksel parazitle "hayalet" olarak gelebilir; ISR bitine bakarak ayırt edilir.
bool pic_is_spurious(uint8_t irq) {
    if (irq != 7 && irq != 15) return false;
    uint16_t port = irq == 7 ? PIC1_CMD : PIC2_CMD;
    outb(port, 0x0B); // OCW3: In-Service Register'ı oku
    if (inb(port) & 0x80) return false;
    if (irq == 15) outb(PIC1_CMD, PIC_EOI); // master yine de slave'den kesme gördü
    return true;
}

void irq_register(uint8_t irq, irq_handler_t handler) {
    handlers[irq] = handler;
    pic_unmask(irq);
}

void irq_dispatch(struct interrupt_frame *frame) {
    uint8_t irq = (uint8_t)(frame->vector - IRQ_BASE_VECTOR);
    if (pic_is_spurious(irq)) return;
    if (handlers[irq]) handlers[irq](frame);
    pic_eoi(irq);
}
