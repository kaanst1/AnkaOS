// IDT (Interrupt Descriptor Table): "şu kesme gelirse şu fonksiyona git" tablosu.
// Vektör 0-31 CPU exception'ları, 32-47 ileride PIC üzerinden gelecek donanım kesmeleri.
#include <stdint.h>
#include <stddef.h>
#include "idt.h"
#include "gdt.h"
#include "io.h"
#include "console.h"
#include "kprintf.h"
#include "irq.h"
#include "sched.h"

#define IDT_STUBS 48

struct idt_entry {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t  ist;
    uint8_t  type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t zero;
} __attribute__((packed));

struct idtr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

static struct idt_entry idt[256];
extern const uint64_t isr_stub_table[IDT_STUBS];
extern void isr255(void);

void panic_screen(void); // main.c

static const char *exception_names[32] = {
    "Division Error", "Debug", "Non-Maskable Interrupt", "Breakpoint",
    "Overflow", "Bound Range Exceeded", "Invalid Opcode", "Device Not Available",
    "Double Fault", "Coprocessor Segment Overrun", "Invalid TSS", "Segment Not Present",
    "Stack-Segment Fault", "General Protection Fault", "Page Fault", "Reserved",
    "x87 Floating-Point", "Alignment Check", "Machine Check", "SIMD Floating-Point",
    "Virtualization", "Control Protection", "Reserved", "Reserved",
    "Reserved", "Reserved", "Reserved", "Reserved",
    "Hypervisor Injection", "VMM Communication", "Security", "Reserved",
};

static void idt_set(uint8_t vector, uint64_t handler, uint8_t ist) {
    idt[vector] = (struct idt_entry){
        .offset_low  = handler & 0xFFFF,
        .selector    = GDT_KERNEL_CODE,
        .ist         = ist,
        .type_attr   = 0x8E, // present, ring 0, 64-bit interrupt gate
        .offset_mid  = (handler >> 16) & 0xFFFF,
        .offset_high = (uint32_t)(handler >> 32),
        .zero        = 0,
    };
}

void idt_init(void) {
    for (int i = 0; i < IDT_STUBS; i++)
        idt_set((uint8_t)i, isr_stub_table[i], 0);
    idt_set(8, isr_stub_table[8], IST_DOUBLE_FAULT);
    idt_set(IRQ_SPURIOUS_VECTOR, (uint64_t)isr255, 0);

    struct idtr idtr = { .limit = sizeof(idt) - 1, .base = (uint64_t)idt };
    __asm__ volatile ("lidt %0" : : "m"(idtr) : "memory");
}

void isr_handler(struct interrupt_frame *f) {
    if (f->vector >= IRQ_BASE_VECTOR) {
        irq_dispatch(f); // donanım kesmesi (timer, klavye...)
        return;
    }

    // Breakpoint (int3) zararsızdır: logla ve kaldığın yerden devam et.
    if (f->vector == 3) {
        kprintf("  (int3 yakalandı, rip=%p)\n", (void *)f->rip);
        return;
    }

    gui_lock_panic_bypass();   // başka görev kilidi tutuyor olabilir: panikte kilit bekleme
    console_set_cursor(false);
    console_set_color(0xEF476F);
    kprintf("\n*** EXCEPTION %lu: %s ***\n", f->vector, exception_names[f->vector]);
    console_set_color(0xE0DED4);

    kprintf("  err=%016lx  rip=%016lx\n", f->error_code, f->rip);
    kprintf("  rsp=%016lx  rfl=%016lx  cs=%lx\n", f->rsp, f->rflags, f->cs);
    if (f->vector == 14) {
        uint64_t cr2;
        __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
        kprintf("  cr2=%016lx  (%s, %s, %s)\n", cr2,           // erişilmeye çalışılan adres
                f->error_code & 1 ? "koruma ihlali" : "sayfa yok",
                f->error_code & 2 ? "yazma" : "okuma",
                f->error_code & 4 ? "user mode" : "kernel mode");
    }
    kprintf("  rax=%016lx  rbx=%016lx  rcx=%016lx\n", f->rax, f->rbx, f->rcx);
    kprintf("  rdx=%016lx  rsi=%016lx  rdi=%016lx\n", f->rdx, f->rsi, f->rdi);
    kprintf("  rbp=%016lx  r8 =%016lx  r9 =%016lx\n", f->rbp, f->r8, f->r9);

    klog_err("Sistem durduruldu.");
    panic_screen();
    hcf();
}
