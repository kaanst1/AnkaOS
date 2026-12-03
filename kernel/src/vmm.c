// Sanal bellek: x86_64 4 seviyeli sayfa tabloları (PML4 -> PDPT -> PD -> PT).
//
// Şimdilik Limine'nin kurduğu tabloları kullanıyoruz (kernel, HHDM ve framebuffer zaten
// eşlenmiş). Yeni eşlemeler için gereken ara tablolar PMM'den alınıp HHDM üzerinden yazılır.
#include "mm.h"
#include "kprintf.h"

#define PTE_HUGE      (1ULL << 7)            // PDPT/PD seviyesinde 1 GiB / 2 MiB sayfa
#define PTE_ADDR_MASK 0x000FFFFFFFFFF000ULL

static uint64_t *pml4;

static inline uint64_t read_cr3(void) {
    uint64_t v;
    __asm__ volatile ("mov %%cr3, %0" : "=r"(v));
    return v;
}

static inline void invlpg(uint64_t virt) {
    __asm__ volatile ("invlpg (%0)" : : "r"(virt) : "memory");
}

void vmm_init(void) {
    pml4 = phys_to_virt(read_cr3() & PTE_ADDR_MASK);
}

// Bir alt seviye tabloyu döner; yoksa ve create ise oluşturur. Büyük sayfaya denk gelirse NULL.
static uint64_t *next_table(uint64_t *table, uint64_t index, bool create) {
    uint64_t e = table[index];
    if (e & PTE_PRESENT) {
        if (e & PTE_HUGE) return NULL;
        return phys_to_virt(e & PTE_ADDR_MASK);
    }
    if (!create) return NULL;
    uint64_t page = pmm_alloc();
    if (!page) return NULL;
    uint64_t *t = phys_to_virt(page);
    for (int i = 0; i < 512; i++) t[i] = 0;
    // Ara seviyelerde izinleri geniş tut; asıl kısıtlama son seviyedeki girişte
    table[index] = page | PTE_PRESENT | PTE_WRITABLE | PTE_USER;
    return t;
}

static uint64_t *walk(uint64_t virt, bool create) {
    uint64_t *pdpt = next_table(pml4, (virt >> 39) & 511, create);
    if (!pdpt) return NULL;
    uint64_t *pd = next_table(pdpt, (virt >> 30) & 511, create);
    if (!pd) return NULL;
    uint64_t *pt = next_table(pd, (virt >> 21) & 511, create);
    if (!pt) return NULL;
    return &pt[(virt >> 12) & 511];
}

bool vmm_map(uint64_t virt, uint64_t phys, uint64_t flags) {
    uint64_t *pte = walk(virt, true);
    if (!pte) return false;
    if (*pte & PTE_PRESENT) {
        klog_warn("VMM: %p zaten eşlenmiş", (void *)virt);
        return false;
    }
    *pte = (phys & PTE_ADDR_MASK) | flags | PTE_PRESENT;
    invlpg(virt);
    return true;
}

uint64_t vmm_unmap(uint64_t virt) {
    uint64_t *pte = walk(virt, false);
    if (!pte || !(*pte & PTE_PRESENT)) return 0;
    uint64_t phys = *pte & PTE_ADDR_MASK;
    *pte = 0;
    invlpg(virt);
    return phys;
}

uint64_t vmm_translate(uint64_t virt) {
    uint64_t e = pml4[(virt >> 39) & 511];
    if (!(e & PTE_PRESENT)) return 0;
    uint64_t *pdpt = phys_to_virt(e & PTE_ADDR_MASK);

    e = pdpt[(virt >> 30) & 511];
    if (!(e & PTE_PRESENT)) return 0;
    if (e & PTE_HUGE) return (e & 0x000FFFFFC0000000ULL) + (virt & 0x3FFFFFFF);   // 1 GiB
    uint64_t *pd = phys_to_virt(e & PTE_ADDR_MASK);

    e = pd[(virt >> 21) & 511];
    if (!(e & PTE_PRESENT)) return 0;
    if (e & PTE_HUGE) return (e & 0x000FFFFFFFE00000ULL) + (virt & 0x1FFFFF);     // 2 MiB
    uint64_t *pt = phys_to_virt(e & PTE_ADDR_MASK);

    e = pt[(virt >> 12) & 511];
    if (!(e & PTE_PRESENT)) return 0;
    return (e & PTE_ADDR_MASK) + (virt & 0xFFF);
}

// MMIO eşlemeleri için ayrılmış sanal bölge
#define MMIO_BASE 0xFFFFB00000000000ULL
static uint64_t mmio_next = MMIO_BASE;

volatile void *vmm_map_mmio(uint64_t phys, uint64_t size) {
    uint64_t start = phys & ~(PAGE_SIZE - 1);
    uint64_t pages = (phys + size - start + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t virt = mmio_next;
    for (uint64_t i = 0; i < pages; i++)
        if (!vmm_map(virt + i * PAGE_SIZE, start + i * PAGE_SIZE, PTE_WRITABLE | PTE_PCD | PTE_PWT))
            return NULL;
    mmio_next += pages * PAGE_SIZE;
    return (volatile void *)(virt + (phys - start));
}
