// Sanal bellek: x86_64 4 seviyeli sayfa tabloları (PML4 -> PDPT -> PD -> PT).
//
// Kernel, Limine'nin kurduğu tabloları kullanır. Her kullanıcı programının kendi PML4'ü
// vardır: alt yarı (0x0000_0000_0000_0000 - 0x0000_7FFF_FFFF_FFFF) programa özel, üst yarı
// kernel'in PML4'ünden kopyalanır (aynı alt tabloları gösterir, yani tüm adres alanlarında ortak).
// Tablolar PMM'den alınır ve HHDM üzerinden yazılır.
#include "mm.h"
#include "kprintf.h"
#include "irq.h"

#define PTE_HUGE      (1ULL << 7)            // PDPT/PD seviyesinde 1 GiB / 2 MiB sayfa
#define PTE_ADDR_MASK 0x000FFFFFFFFFF000ULL

#define HEAP_BASE_ADDR 0xFFFFA00000000000ULL
#define MMIO_BASE      0xFFFFB00000000000ULL

static uint64_t kernel_pml4_phys;
static uint64_t *kernel_pml4;

static inline uint64_t read_cr3(void) {
    uint64_t v;
    __asm__ volatile ("mov %%cr3, %0" : "=r"(v));
    return v;
}

static inline void invlpg(uint64_t virt) {
    __asm__ volatile ("invlpg (%0)" : : "r"(virt) : "memory");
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

static uint64_t *walk(uint64_t *pml4, uint64_t virt, bool create) {
    uint64_t *pdpt = next_table(pml4, (virt >> 39) & 511, create);
    if (!pdpt) return NULL;
    uint64_t *pd = next_table(pdpt, (virt >> 30) & 511, create);
    if (!pd) return NULL;
    uint64_t *pt = next_table(pd, (virt >> 21) & 511, create);
    if (!pt) return NULL;
    return &pt[(virt >> 12) & 511];
}

void vmm_init(void) {
    kernel_pml4_phys = read_cr3() & PTE_ADDR_MASK;
    kernel_pml4 = phys_to_virt(kernel_pml4_phys);
    // Kernel heap ve MMIO bölgelerinin PML4 girişlerini şimdi oluştur: kullanıcı adres alanları
    // üst yarıyı açılışta kopyalıyor, sonradan eklenen bir PML4 girişini göremezlerdi.
    next_table(kernel_pml4, (HEAP_BASE_ADDR >> 39) & 511, true);
    next_table(kernel_pml4, (MMIO_BASE >> 39) & 511, true);

    // SMAP açıksa kernel, sistem çağrılarında kullanıcı belleğini okuyamaz: kapat
    // (işaretçiler vmm_user_ok ile elle doğrulanıyor)
    uint64_t cr4;
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    if (cr4 & (1ULL << 21)) {
        cr4 &= ~(1ULL << 21);
        __asm__ volatile ("mov %0, %%cr4" : : "r"(cr4));
    }
}

uint64_t vmm_kernel_space(void) { return kernel_pml4_phys; }

bool vmm_map(uint64_t virt, uint64_t phys, uint64_t flags) {
    return vmm_map_in(kernel_pml4_phys, virt, phys, flags);
}

bool vmm_map_in(uint64_t space, uint64_t virt, uint64_t phys, uint64_t flags) {
    uint64_t f = irq_save();
    uint64_t *pte = walk(phys_to_virt(space), virt, true);
    bool ok = pte && !(*pte & PTE_PRESENT);
    if (ok) {
        *pte = (phys & PTE_ADDR_MASK) | flags | PTE_PRESENT;
        if ((read_cr3() & PTE_ADDR_MASK) == space || virt >= 0xFFFF800000000000ULL) invlpg(virt);
    }
    irq_restore(f);
    if (pte && !ok) klog_warn("VMM: %p zaten eşlenmiş", (void *)virt);
    return ok;
}

uint64_t vmm_unmap(uint64_t virt) {
    uint64_t *pte = walk(kernel_pml4, virt, false);
    if (!pte || !(*pte & PTE_PRESENT)) return 0;
    uint64_t phys = *pte & PTE_ADDR_MASK;
    *pte = 0;
    invlpg(virt);
    return phys;
}

static uint64_t translate_in(uint64_t *pml4, uint64_t virt) {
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

uint64_t vmm_translate(uint64_t virt) { return translate_in(kernel_pml4, virt); }

// ---- kullanıcı adres alanları --------------------------------------------------

uint64_t vmm_space_create(void) {
    uint64_t page = pmm_alloc();
    if (!page) return 0;
    uint64_t *p = phys_to_virt(page);
    for (int i = 0; i < 256; i++) p[i] = 0;                  // alt yarı: programa özel, boş
    for (int i = 256; i < 512; i++) p[i] = kernel_pml4[i];   // üst yarı: kernel, ortak
    return page;
}

// Alt yarıdaki tüm sayfaları ve tabloları serbest bırakır, PML4'ü de geri verir.
// Bu adres alanı o an yüklü OLMAMALI.
void vmm_space_destroy(uint64_t space) {
    uint64_t *pml4 = phys_to_virt(space);
    for (int i = 0; i < 256; i++) {
        if (!(pml4[i] & PTE_PRESENT)) continue;
        uint64_t *pdpt = phys_to_virt(pml4[i] & PTE_ADDR_MASK);
        for (int j = 0; j < 512; j++) {
            if (!(pdpt[j] & PTE_PRESENT) || (pdpt[j] & PTE_HUGE)) continue;
            uint64_t *pd = phys_to_virt(pdpt[j] & PTE_ADDR_MASK);
            for (int k = 0; k < 512; k++) {
                if (!(pd[k] & PTE_PRESENT) || (pd[k] & PTE_HUGE)) continue;
                uint64_t *pt = phys_to_virt(pd[k] & PTE_ADDR_MASK);
                for (int l = 0; l < 512; l++)
                    if (pt[l] & PTE_PRESENT) pmm_free(pt[l] & PTE_ADDR_MASK);
                pmm_free(pd[k] & PTE_ADDR_MASK);
            }
            pmm_free(pdpt[j] & PTE_ADDR_MASK);
        }
        pmm_free(pml4[i] & PTE_ADDR_MASK);
    }
    pmm_free(space);
}

// Adres alanının alt yarısında kullandığı fiziksel sayfa sayısı (veri + sayfa tabloları)
uint64_t vmm_space_pages(uint64_t space) {
    if (!space) return 0;
    uint64_t *pml4 = phys_to_virt(space), n = 1;
    for (int i = 0; i < 256; i++) {
        if (!(pml4[i] & PTE_PRESENT)) continue;
        uint64_t *pdpt = phys_to_virt(pml4[i] & PTE_ADDR_MASK);
        n++;
        for (int j = 0; j < 512; j++) {
            if (!(pdpt[j] & PTE_PRESENT) || (pdpt[j] & PTE_HUGE)) continue;
            uint64_t *pd = phys_to_virt(pdpt[j] & PTE_ADDR_MASK);
            n++;
            for (int k = 0; k < 512; k++) {
                if (!(pd[k] & PTE_PRESENT) || (pd[k] & PTE_HUGE)) continue;
                uint64_t *pt = phys_to_virt(pd[k] & PTE_ADDR_MASK);
                n++;
                for (int l = 0; l < 512; l++) n += pt[l] & PTE_PRESENT;
            }
        }
    }
    return n;
}

void vmm_space_activate(uint64_t space) {
    if ((read_cr3() & PTE_ADDR_MASK) != space)
        __asm__ volatile ("mov %0, %%cr3" : : "r"(space) : "memory");
}

// [virt, virt+len) aralığı şu anki adres alanında kullanıcıya açık (ve yazılacaksa yazılabilir) mı?
bool vmm_user_ok(uint64_t virt, uint64_t len, bool write) {
    if (len == 0) return true;
    if (virt + len < virt || virt + len > 0x0000800000000000ULL) return false;   // alt yarı dışı
    uint64_t *pml4 = phys_to_virt(read_cr3() & PTE_ADDR_MASK);
    for (uint64_t page = virt & ~(PAGE_SIZE - 1); page < virt + len; page += PAGE_SIZE) {
        uint64_t need = PTE_PRESENT | PTE_USER | (write ? PTE_WRITABLE : 0);
        uint64_t *t = pml4;
        for (int level = 3; level >= 0; level--) {
            uint64_t e = t[(page >> (12 + 9 * level)) & 511];
            if ((e & need) != need || (level > 0 && (e & PTE_HUGE))) return false;
            if (level > 0) t = phys_to_virt(e & PTE_ADDR_MASK);
        }
    }
    return true;
}

// ---- MMIO --------------------------------------------------------------------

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
