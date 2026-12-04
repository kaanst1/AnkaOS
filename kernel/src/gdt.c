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

#define MAX_CPUS 16
// Her işlemcinin kendi GDT'si ve TSS'i var: ring 3'ten kesme gelince geçilecek kernel stack'i
// (RSP0) o işlemcide çalışan programa göre değişir. GDT'nin adresi aynı zamanda işlemcinin
// numarasını verir (sgdt ucuz ve her yerde kullanılabilir).
static struct tss tss[MAX_CPUS];
static uint64_t gdt[MAX_CPUS][7]; // null, kcode, kdata, udata, ucode, tss(2 slot)

static uint8_t double_fault_stack[MAX_CPUS][8192] __attribute__((aligned(16)));
static uint8_t kernel_interrupt_stack[16384] __attribute__((aligned(16)));

int gdt_cpu_index(void) {
    struct gdtr g;
    __asm__ volatile ("sgdt %0" : "=m"(g));
    return (int)((g.base - (uint64_t)gdt) / sizeof gdt[0]);
}

static void load(int cpu) {
    struct gdtr gdtr = { .limit = sizeof(gdt[0]) - 1, .base = (uint64_t)gdt[cpu] };
    __asm__ volatile ("lgdt %0" : : "m"(gdtr) : "memory");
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

// cpu numaralı işlemcinin GDT/TSS'ini kurar ve bu işlemciye yükler (BSP: 0, AP'ler: 1..)
void gdt_init_cpu(int cpu) {
    uint64_t *g = gdt[cpu];
    struct tss *t = &tss[cpu];
    g[0] = 0;                     // zorunlu boş giriş
    g[1] = 0x00AF9A000000FFFFULL; // kernel code: present, ring 0, executable, long mode
    g[2] = 0x00CF92000000FFFFULL; // kernel data: present, ring 0, writable
    g[3] = 0x00CFF2000000FFFFULL; // user data:   present, ring 3, writable
    g[4] = 0x00AFFA000000FFFFULL; // user code:   present, ring 3, executable, long mode

    t->ist[IST_DOUBLE_FAULT - 1] = (uint64_t)double_fault_stack[cpu] + sizeof(double_fault_stack[cpu]);
    t->rsp[0] = (uint64_t)kernel_interrupt_stack + sizeof(kernel_interrupt_stack);
    t->iomap_base = sizeof(struct tss); // I/O izin haritası yok

    uint64_t base = (uint64_t)t;
    uint64_t limit = sizeof(struct tss) - 1;
    g[5] = (limit & 0xFFFF)
         | ((base & 0xFFFFFF) << 16)
         | (0x89ULL << 40)               // present, 64-bit available TSS
         | (((limit >> 16) & 0xF) << 48)
         | (((base >> 24) & 0xFF) << 56);
    g[6] = base >> 32;
    load(cpu);
}

void gdt_init(void) { gdt_init_cpu(0); }

// Ring 3'teki bir program kesintiye uğrayınca bu işlemcinin geçeceği kernel stack'i
void gdt_set_kernel_stack(uint64_t top) { tss[gdt_cpu_index()].rsp[0] = top; }
