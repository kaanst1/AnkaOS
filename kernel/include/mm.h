#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define PAGE_SIZE ((uint64_t)4096)

struct limine_memmap_response;

// ---- Fiziksel bellek (PMM): 4 KiB'lık sayfa çerçeveleri, bitmap ile ----
void pmm_init(struct limine_memmap_response *memmap, uint64_t hhdm_offset);
uint64_t pmm_alloc(void);           // fiziksel adres; bellek bittiyse 0
void pmm_free(uint64_t phys);
uint64_t pmm_alloc_contig(uint64_t count);   // bitişik sayfalar (4 GiB altında); yoksa 0

struct pmm_stats {
    uint64_t usable_pages;          // işletim sisteminin kullanabildiği toplam sayfa
    uint64_t used_pages;            // şu an ayrılmış sayfa (bitmap'in kendisi dahil)
    uint64_t reclaimable_pages;     // önyükleyicinin bıraktığı, henüz geri alınmamış bellek
    uint64_t highest_address;
};
void pmm_get_stats(struct pmm_stats *out);

// HHDM: tüm fiziksel bellek bu ofsetle sanal adres alanına eşlenmiş durumda
uint64_t hhdm_offset(void);
static inline void *phys_to_virt(uint64_t phys) { return (void *)(phys + hhdm_offset()); }

// ---- Sanal bellek (VMM): 4 seviyeli sayfa tabloları ----
#define PTE_PRESENT  (1ULL << 0)
#define PTE_WRITABLE (1ULL << 1)
#define PTE_USER     (1ULL << 2)
#define PTE_PWT      (1ULL << 3)
#define PTE_PCD      (1ULL << 4)   // önbelleği kapat (MMIO için)

void vmm_init(void);
bool vmm_map(uint64_t virt, uint64_t phys, uint64_t flags);
uint64_t vmm_unmap(uint64_t virt);           // eşlenmiş fiziksel adresi döner (yoksa 0)
uint64_t vmm_translate(uint64_t virt);       // sanal -> fiziksel (eşlenmemişse 0)
// Adres alanları (her kullanıcı programının kendi PML4'ü; değer = PML4'ün fiziksel adresi)
uint64_t vmm_kernel_space(void);
uint64_t vmm_space_create(void);                     // alt yarı boş, üst yarı kernel
void vmm_space_destroy(uint64_t space);              // alt yarıdaki her şeyi serbest bırakır
uint64_t vmm_space_pages(uint64_t space);              // alt yarıda kullanılan sayfalar (tablolar dahil)
void vmm_space_activate(uint64_t space);             // CR3'e yükle
bool vmm_map_in(uint64_t space, uint64_t virt, uint64_t phys, uint64_t flags);
// Kullanıcıdan gelen işaretçi aralığı şu anki adres alanında erişilebilir mi?
bool vmm_user_ok(uint64_t virt, uint64_t len, bool write);
// Donanım register alanını (MMIO) önbelleksiz eşler, sanal adresini döner (başarısızsa NULL)
volatile void *vmm_map_mmio(uint64_t phys, uint64_t size);

// ---- Kernel heap ----
void heap_init(void);
void *kmalloc(size_t size);
void *kzalloc(size_t size);                  // sıfırlanmış
void *krealloc(void *ptr, size_t size);
void kfree(void *ptr);

struct heap_stats {
    uint64_t mapped_bytes;          // heap için eşlenmiş toplam bellek
    uint64_t used_bytes;            // kullanımdaki bloklar (başlıklar hariç)
    uint64_t free_bytes;
    uint64_t blocks, free_blocks;
};
void heap_get_stats(struct heap_stats *out);
bool heap_check(void);                       // bütünlük kontrolü (bozulma varsa false)
