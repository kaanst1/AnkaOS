// GDT (Global Descriptor Table) + TSS (Task State Segment)
//
// 64-bit modda segmentasyon neredeyse kapalı; GDT'nin asıl işi:
//   - CPU'ya hangi kodun kernel (ring 0), hangisinin kullanıcı (ring 3) olduğunu söylemek
//   - TSS'i tanıtmak: kesme gelince hangi stack'e geçileceği (RSP0, IST) burada durur.
#include <stdint.h>
#include "gdt.h"

struct tss {
    uint32_t reserved0;
    uint64_t rsp[3];      // ring 3 -> ring 0 geçişinde kullanılacak stack (ileride)
    uint64_t reserved1;
    uint64_t ist[7];      // Interrupt Stack Table: belirli kesmeler için ayrı stack'ler
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} __attribute__((packed));

struct gdtr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

static struct tss tss;
static uint64_t gdt[7]; // null, kcode, kdata, udata, ucode, tss(2 slot)

static uint8_t double_fault_stack[16384] __attribute__((aligned(16)));
static uint8_t kernel_interrupt_stack[16384] __attribute__((aligned(16)));

// GDT'yi yükleyip segment register'larını yeniler (BSP ve AP'ler)
void gdt_load(void) {
    struct gdtr gdtr = { .limit = sizeof(gdt) - 1, .base = (uint64_t)gdt };
    __asm__ volatile ("lgdt %0" : : "m"(gdtr) : "memory");
    __asm__ volatile (
        "pushq %[kcode]\n\t"
        "leaq 1f(%%rip), %%rax\n\t"
        "pushq %%rax\n\t"
        "lretq\n\t"
        "1:\n\t"
        "movw %[kdata], %%ax\n\t"
        "movw %%ax, %%ds\n\t"
        "movw %%ax, %%es\n\t"
        "movw %%ax, %%ss\n\t"
        "movw %%ax, %%fs\n\t"
        "movw %%ax, %%gs\n\t"
        :
        : [kcode] "i"(GDT_KERNEL_CODE), [kdata] "i"(GDT_KERNEL_DATA)
        : "rax", "memory");
}

void gdt_init(void) {
    gdt[0] = 0;                     // zorunlu boş giriş
    gdt[1] = 0x00AF9A000000FFFFULL; // kernel code: present, ring 0, executable, long mode
    gdt[2] = 0x00CF92000000FFFFULL; // kernel data: present, ring 0, writable
    gdt[3] = 0x00CFF2000000FFFFULL; // user data:   present, ring 3, writable
    gdt[4] = 0x00AFFA000000FFFFULL; // user code:   present, ring 3, executable, long mode

    tss.ist[IST_DOUBLE_FAULT - 1] = (uint64_t)double_fault_stack + sizeof(double_fault_stack);
    tss.rsp[0] = (uint64_t)kernel_interrupt_stack + sizeof(kernel_interrupt_stack);
    tss.iomap_base = sizeof(tss); // I/O izin haritası yok

    uint64_t base = (uint64_t)&tss;
    uint64_t limit = sizeof(tss) - 1;
    gdt[5] = (limit & 0xFFFF)
           | ((base & 0xFFFFFF) << 16)
           | (0x89ULL << 40)               // present, 64-bit available TSS
           | (((limit >> 16) & 0xF) << 48)
           | (((base >> 24) & 0xFF) << 56);
    gdt[6] = base >> 32;

    gdt_load();

    // CS doğrudan "mov" ile değişmez: far return ile yeni kod segmentine atlıyoruz.
    __asm__ volatile (
        "pushq %[kcode]\n\t"
        "leaq 1f(%%rip), %%rax\n\t"
        "pushq %%rax\n\t"
        "lretq\n\t"
        "1:\n\t"
        "movw %[kdata], %%ax\n\t"
        "movw %%ax, %%ds\n\t"
        "movw %%ax, %%es\n\t"
        "movw %%ax, %%ss\n\t"
        "movw %%ax, %%fs\n\t"
        "movw %%ax, %%gs\n\t"
        :
        : [kcode] "i"(GDT_KERNEL_CODE), [kdata] "i"(GDT_KERNEL_DATA)
        : "rax", "memory");

    __asm__ volatile ("ltr %w0" : : "r"((uint16_t)GDT_TSS) : "memory");
}

// Ring 3'teki bir program kesintiye uğrayınca işlemcinin geçeceği kernel stack'i
void gdt_set_kernel_stack(uint64_t top) { tss.rsp[0] = top; }
