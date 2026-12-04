// Donanım kesmeleri: Local APIC + I/O APIC (ACPI MADT'den), yoksa eski 8259 PIC.
//
// ISA IRQ'ları (0 timer, 1 klavye, 12 fare...) her iki modda da IDT'de 32+irq vektörüne gelir.
// APIC modunda I/O APIC, IRQ'yu MADT'nin söylediği GSI'dan alıp bu vektörle işlemciye yollar.
#include <stddef.h>
#include "irq.h"
#include "io.h"
#include "acpi.h"
#include "mm.h"
#include "kprintf.h"

#define PIC1_CMD  0x20
#define PIC1_DATA 0x21
#define PIC2_CMD  0xA0
#define PIC2_DATA 0xA1
#define PIC_EOI   0x20

#define IA32_APIC_BASE_MSR 0x1B
#define APIC_GLOBAL_ENABLE (1ULL << 11)

// Local APIC register ofsetleri
#define LAPIC_ID    0x020
#define LAPIC_TPR   0x080
#define LAPIC_EOI   0x0B0
#define LAPIC_SVR   0x0F0
#define LAPIC_ESR   0x280

static irq_handler_t handlers[16];
static bool apic_mode;
static volatile uint32_t *lapic;
static struct acpi_info acpi;
static volatile uint32_t *ioapic_regs[ACPI_MAX_IOAPICS];
static uint32_t ioapic_count_gsi[ACPI_MAX_IOAPICS];
static uint32_t bsp_apic_id;

static inline void io_wait(void) { outb(0x80, 0); }

static inline uint64_t rdmsr(uint32_t msr) {
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

static inline void wrmsr(uint32_t msr, uint64_t value) {
    __asm__ volatile ("wrmsr" : : "c"(msr), "a"((uint32_t)value), "d"((uint32_t)(value >> 32)));
}

// ---- 8259 PIC ----------------------------------------------------------------

static void pic_remap_and_mask(uint8_t mask1, uint8_t mask2) {
    outb(PIC1_CMD, 0x11); io_wait();            // ICW1: başlat
    outb(PIC2_CMD, 0x11); io_wait();
    outb(PIC1_DATA, IRQ_BASE_VECTOR); io_wait(); // ICW2: vektör ofsetleri
    outb(PIC2_DATA, IRQ_BASE_VECTOR + 8); io_wait();
    outb(PIC1_DATA, 1 << 2); io_wait();         // ICW3: slave IRQ2'de
    outb(PIC2_DATA, 2); io_wait();
    outb(PIC1_DATA, 0x01); io_wait();           // ICW4: 8086 modu
    outb(PIC2_DATA, 0x01); io_wait();
    outb(PIC1_DATA, mask1);
    outb(PIC2_DATA, mask2);
}

static void pic_unmask(uint8_t irq) {
    if (irq >= 8) {
        outb(PIC2_DATA, inb(PIC2_DATA) & ~(1 << (irq - 8)));
        irq = 2;
    }
    outb(PIC1_DATA, inb(PIC1_DATA) & ~(1 << irq));
}

static bool pic_is_spurious(uint8_t irq) {
    if (irq != 7 && irq != 15) return false;
    uint16_t port = irq == 7 ? PIC1_CMD : PIC2_CMD;
    outb(port, 0x0B);
    if (inb(port) & 0x80) return false;
    if (irq == 15) outb(PIC1_CMD, PIC_EOI);
    return true;
}

// ---- I/O APIC ----------------------------------------------------------------

static uint32_t ioapic_read(int i, uint32_t reg) {
    ioapic_regs[i][0] = reg;          // IOREGSEL
    return ioapic_regs[i][4];         // IOWIN (+0x10)
}

static void ioapic_write(int i, uint32_t reg, uint32_t value) {
    ioapic_regs[i][0] = reg;
    ioapic_regs[i][4] = value;
}

static void ioapic_set_entry(uint32_t gsi, uint8_t vector, bool active_low, bool level, bool masked) {
    for (int i = 0; i < acpi.ioapic_count; i++) {
        uint32_t base = acpi.ioapics[i].gsi_base;
        if (gsi < base || gsi >= base + ioapic_count_gsi[i]) continue;
        uint32_t pin = gsi - base;
        uint32_t low = vector | (active_low ? 1u << 13 : 0) | (level ? 1u << 15 : 0) | (masked ? 1u << 16 : 0);
        ioapic_write(i, 0x11 + 2 * pin, bsp_apic_id << 24);   // hedef işlemci
        ioapic_write(i, 0x10 + 2 * pin, low);
        return;
    }
}

static inline void lapic_write(uint32_t reg, uint32_t v) { lapic[reg / 4] = v; }
static inline uint32_t lapic_read(uint32_t reg) { return lapic[reg / 4]; }

static bool apic_init(void *rsdp) {
    if (!rsdp || !acpi_init(rsdp, &acpi)) return false;

    lapic = vmm_map_mmio(acpi.lapic_phys, PAGE_SIZE);
    if (!lapic) return false;
    for (int i = 0; i < acpi.ioapic_count; i++) {
        ioapic_regs[i] = vmm_map_mmio(acpi.ioapics[i].phys, 0x20);
        if (!ioapic_regs[i]) return false;
        ioapic_count_gsi[i] = ((ioapic_read(i, 1) >> 16) & 0xFF) + 1;   // redirection giriş sayısı
    }

    // Eski PIC'i yeniden eşle (hayalet kesmeler istisnalarla çakışmasın) ve tamamen sustur
    pic_remap_and_mask(0xFF, 0xFF);

    // Local APIC: açık olduğundan emin ol, öncelik eşiği 0, sahte kesme vektörü 0xFF
    wrmsr(IA32_APIC_BASE_MSR, rdmsr(IA32_APIC_BASE_MSR) | APIC_GLOBAL_ENABLE);
    lapic_write(LAPIC_TPR, 0);
    lapic_write(LAPIC_SVR, 0x100 | IRQ_SPURIOUS_VECTOR);
    lapic_write(LAPIC_ESR, 0);
    bsp_apic_id = lapic_read(LAPIC_ID) >> 24;

    // Tüm I/O APIC girişlerini maskele; sürücüler irq_register ile açar
    for (int i = 0; i < acpi.ioapic_count; i++)
        for (uint32_t pin = 0; pin < ioapic_count_gsi[i]; pin++)
            ioapic_write(i, 0x10 + 2 * pin, 1u << 16);
    return true;
}

// ---- genel API ---------------------------------------------------------------

bool irq_init(void *rsdp) {
    apic_mode = apic_init(rsdp);
    if (!apic_mode) {
        // Yedek yol: eski PIC. Limine local APIC'i açık bırakıp PIC'in bağlı olduğu LINT0'ı
        // maskelediği için local APIC'i kapatmak gerekiyor (sonradan yeniden açılamaz).
        wrmsr(IA32_APIC_BASE_MSR, rdmsr(IA32_APIC_BASE_MSR) & ~APIC_GLOBAL_ENABLE);
        pic_remap_and_mask(0xFF, 0xFF);
    }
    return apic_mode;
}

void irq_info(struct irq_info *out) {
    out->apic = apic_mode;
    out->cpu_count = apic_mode ? acpi.cpu_count : 1;
    out->ioapic_count = apic_mode ? acpi.ioapic_count : 0;
    out->lapic_phys = apic_mode ? acpi.lapic_phys : 0;
    out->timer_gsi = apic_mode ? acpi.isa[0].gsi : 0;
}

void irq_register(uint8_t irq, irq_handler_t handler) {
    handlers[irq] = handler;
    if (apic_mode) {
        struct acpi_irq_route r = acpi.isa[irq];
        ioapic_set_entry(r.gsi, (uint8_t)(IRQ_BASE_VECTOR + irq), r.active_low, r.level, false);
    } else {
        pic_unmask(irq);
    }
}

void irq_dispatch(struct interrupt_frame *frame) {
    if (frame->vector == IRQ_SPURIOUS_VECTOR) return;   // APIC sahte kesmesi: EOI gönderilmez
    uint8_t irq = (uint8_t)(frame->vector - IRQ_BASE_VECTOR);
    if (irq >= 16) return;

    // EOI işleyiciden ÖNCE: timer işleyicisi başka bir göreve geçebilir ve buraya ancak
    // o görev geri seçilince dönülür. EOI geç kalsa yeni görevde kesme gelmezdi.
    if (apic_mode) {
        lapic_write(LAPIC_EOI, 0);
    } else {
        if (pic_is_spurious(irq)) return;
        if (irq >= 8) outb(PIC2_CMD, PIC_EOI);
        outb(PIC1_CMD, PIC_EOI);
    }
    if (handlers[irq]) handlers[irq](frame);
}

// ---- SMP için Local APIC yardımcıları ----------------------------------------
#define LAPIC_ICR_LOW  0x300
#define LAPIC_ICR_HIGH 0x310

bool lapic_ready(void) { return apic_mode && lapic; }
void lapic_eoi(void) { if (lapic) lapic_write(LAPIC_EOI, 0); }
uint32_t lapic_id(void) { return lapic ? lapic_read(LAPIC_ID) >> 24 : 0; }

// Bir işlemciye IPI (işlemciler arası kesme) gönderir
void lapic_send_ipi(uint32_t apic_id, uint8_t vector) {
    if (!lapic) return;
    uint64_t f = irq_save();
    while (lapic_read(LAPIC_ICR_LOW) & (1u << 12)) { }      // önceki IPI teslim edilsin
    lapic_write(LAPIC_ICR_HIGH, apic_id << 24);
    lapic_write(LAPIC_ICR_LOW, vector);                      // sabit teslim, fiziksel hedef
    irq_restore(f);
}

// Kendisi hariç tüm işlemcilere IPI (kısayol: tek ICR yazımı)
void lapic_send_ipi_others(uint8_t vector) {
    if (!lapic) return;
    uint64_t f = irq_save();
    while (lapic_read(LAPIC_ICR_LOW) & (1u << 12)) { }
    lapic_write(LAPIC_ICR_LOW, (3u << 18) | vector);
    irq_restore(f);
}

// AP'de: öncelik eşiği 0, APIC yazılımsal olarak açık
void lapic_init_ap(void) {
    if (!lapic) return;
    lapic_write(LAPIC_TPR, 0);
    lapic_write(LAPIC_SVR, 0x100 | IRQ_SPURIOUS_VECTOR);
}
