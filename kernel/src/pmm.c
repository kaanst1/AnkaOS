// Fiziksel bellek yöneticisi: her 4 KiB'lık sayfa için bitmap'te bir bit (1 = dolu).
//
// Açılışta Limine'nin bellek haritası okunur, sadece "USABLE" bölgeler boş işaretlenir.
// Bitmap'in kendisi de bu bölgelerden birine yerleştirilir ve dolu işaretlenir.
#include <limine.h>
#include "mm.h"
#include "kprintf.h"
#include "irq.h"

static uint8_t *bitmap;
static uint64_t bitmap_pages;       // bitmap'in kapsadığı sayfa sayısı
static uint64_t usable_pages, used_pages, reclaimable_pages, highest;
static uint64_t next_hint;          // aramaya buradan başla (hızlı ayırma için)
static uint64_t hhdm;

uint64_t hhdm_offset(void) { return hhdm; }

static inline void bit_set(uint64_t page)   { bitmap[page / 8] |= (uint8_t)(1 << (page % 8)); }
static inline void bit_clear(uint64_t page) { bitmap[page / 8] &= (uint8_t)~(1 << (page % 8)); }
static inline bool bit_test(uint64_t page)  { return bitmap[page / 8] & (1 << (page % 8)); }

void pmm_init(struct limine_memmap_response *memmap, uint64_t hhdm_off) {
    hhdm = hhdm_off;

    // 1) En yüksek kullanılabilir adres -> bitmap boyutu
    for (uint64_t i = 0; i < memmap->entry_count; i++) {
        struct limine_memmap_entry *e = memmap->entries[i];
        if (e->type == LIMINE_MEMMAP_USABLE || e->type == LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE) {
            uint64_t end = e->base + e->length;
            if (end > highest) highest = end;
        }
        if (e->type == LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE) reclaimable_pages += e->length / PAGE_SIZE;
    }
    bitmap_pages = highest / PAGE_SIZE;
    uint64_t bitmap_bytes = (bitmap_pages + 7) / 8;

    // 2) Bitmap'i sığdığı ilk kullanılabilir bölgeye koy
    uint64_t bitmap_phys = 0;
    for (uint64_t i = 0; i < memmap->entry_count; i++) {
        struct limine_memmap_entry *e = memmap->entries[i];
        if (e->type == LIMINE_MEMMAP_USABLE && e->length >= bitmap_bytes) {
            bitmap_phys = e->base;
            break;
        }
    }
    if (!bitmap_phys) {
        klog_err("PMM: bitmap için yer yok");
        return;
    }
    bitmap = phys_to_virt(bitmap_phys);

    // 3) Hepsini dolu say, sonra USABLE bölgeleri boşalt
    for (uint64_t i = 0; i < bitmap_bytes; i++) bitmap[i] = 0xFF;
    for (uint64_t i = 0; i < memmap->entry_count; i++) {
        struct limine_memmap_entry *e = memmap->entries[i];
        if (e->type != LIMINE_MEMMAP_USABLE) continue;
        uint64_t first = (e->base + PAGE_SIZE - 1) / PAGE_SIZE;
        uint64_t last = (e->base + e->length) / PAGE_SIZE;
        for (uint64_t p = first; p < last; p++) {
            bit_clear(p);
            usable_pages++;
        }
    }

    // 4) Bitmap'in kendi sayfalarını ve 0. sayfayı (0 = "hata" anlamında) dolu işaretle
    uint64_t bm_first = bitmap_phys / PAGE_SIZE;
    uint64_t bm_count = (bitmap_bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    for (uint64_t p = bm_first; p < bm_first + bm_count; p++) {
        bit_set(p);
        used_pages++;
    }
    if (!bit_test(0)) { bit_set(0); used_pages++; }
}

static uint64_t pmm_alloc_locked(void);

uint64_t pmm_alloc(void) {
    uint64_t f = irq_save();
    uint64_t p = pmm_alloc_locked();
    irq_restore(f);
    return p;
}

static uint64_t pmm_alloc_locked(void) {
    for (uint64_t n = 0; n < bitmap_pages; n++) {
        uint64_t p = (next_hint + n) % bitmap_pages;
        if (bitmap[p / 8] == 0xFF) { // bu bayttaki 8 sayfa da dolu: hızlıca atla
            n += 7 - (p % 8);
            continue;
        }
        if (!bit_test(p)) {
            bit_set(p);
            used_pages++;
            next_hint = p + 1;
            return p * PAGE_SIZE;
        }
    }
    return 0; // bellek bitti
}

// count adet fiziksel olarak bitişik sayfa (eski donanımların DMA tamponları için). 4 GiB altında.
uint64_t pmm_alloc_contig(uint64_t count) {
    uint64_t f = irq_save();
    uint64_t limit = bitmap_pages < (1ULL << 20) ? bitmap_pages : (1ULL << 20);
    for (uint64_t start = 1; start + count <= limit; start++) {
        uint64_t k = 0;
        while (k < count && !bit_test(start + k)) k++;
        if (k == count) {
            for (k = 0; k < count; k++) { bit_set(start + k); used_pages++; }
            irq_restore(f);
            return start * PAGE_SIZE;
        }
        start += k;                                   // dolu sayfanın ötesinden devam
    }
    irq_restore(f);
    return 0;
}

void pmm_free(uint64_t phys) {
    uint64_t f = irq_save();
    uint64_t p = phys / PAGE_SIZE;
    if (phys % PAGE_SIZE || p >= bitmap_pages || !bit_test(p)) {
        irq_restore(f);
        klog_warn("PMM: geçersiz/çift serbest bırakma: %p", (void *)phys);
        return;
    }
    bit_clear(p);
    used_pages--;
    if (p < next_hint) next_hint = p;
    irq_restore(f);
}

void pmm_get_stats(struct pmm_stats *out) {
    out->usable_pages = usable_pages;
    out->used_pages = used_pages;
    out->reclaimable_pages = reclaimable_pages;
    out->highest_address = highest;
}
