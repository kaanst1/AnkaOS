// IDT (Interrupt Descriptor Table): "şu kesme gelirse şu fonksiyona git" tablosu.
// Vektör 0-31 CPU exception'ları, 32-47 ileride PIC üzerinden gelecek donanım kesmeleri.
#include <stdint.h>
#include <stddef.h>
#include "idt.h"
#include "gdt.h"
#include "io.h"
#include "serial.h"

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

    struct idtr idtr = { .limit = sizeof(idt) - 1, .base = (uint64_t)idt };
    __asm__ volatile ("lidt %0" : : "m"(idtr) : "memory");

    serial_write("AnkaOS: IDT yuklendi (");
    serial_write_dec(IDT_STUBS);
    serial_write(" vektor)\n");
}

static void dump_reg(const char *name, uint64_t value) {
    serial_write("  ");
    serial_write(name);
    serial_write("=");
    serial_write_hex(value);
    serial_write("\n");
}

void isr_handler(struct interrupt_frame *f) {
    if (f->vector >= 32) {
        // Donanım kesmeleri henüz bağlanmadı (PIC/APIC sonraki adım).
        return;
    }

    serial_write("\n*** EXCEPTION ");
    serial_write_dec(f->vector);
    serial_write(": ");
    serial_write(exception_names[f->vector]);
    serial_write(" ***\n");

    // Breakpoint (int3) zararsızdır: logla ve kaldığın yerden devam et.
    if (f->vector == 3) {
        dump_reg("rip", f->rip);
        return;
    }

    dump_reg("err", f->error_code);
    dump_reg("rip", f->rip);
    dump_reg("rsp", f->rsp);
    dump_reg("cs ", f->cs);
    dump_reg("rfl", f->rflags);
    if (f->vector == 14) {
        uint64_t cr2;
        __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
        dump_reg("cr2", cr2); // erişilmeye çalışılan adres
        serial_write("  ");
        serial_write(f->error_code & 1 ? "koruma ihlali" : "sayfa yok");
        serial_write(f->error_code & 2 ? ", yazma" : ", okuma");
        serial_write(f->error_code & 4 ? ", user mode" : ", kernel mode");
        serial_write("\n");
    }
    dump_reg("rax", f->rax); dump_reg("rbx", f->rbx);
    dump_reg("rcx", f->rcx); dump_reg("rdx", f->rdx);
    dump_reg("rsi", f->rsi); dump_reg("rdi", f->rdi);
    dump_reg("rbp", f->rbp);

    serial_write("Sistem durduruldu.\n");
    panic_screen();
    hcf();
}
