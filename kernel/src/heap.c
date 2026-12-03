// Kernel heap: kmalloc / kfree.
//
// Heap, kendine ait bir sanal adres bölgesinde (HEAP_BASE) büyür; her büyümede PMM'den
// fiziksel sayfa alınıp VMM ile eşlenir. Bellek, adres sırasıyla ardışık bloklardan oluşur:
//
//   [başlık | veri ......][başlık | veri ...][başlık | veri ......] ... heap_end
//
// Ayırma: ilk uygun (first-fit) boş blok bulunur, büyükse bölünür.
// Serbest bırakma: blok boş işaretlenir, boş komşularıyla birleştirilir.
// Her başlıkta sihirli sayı var: bozulma ve çift kfree yakalanır.
#include "mm.h"
#include "kprintf.h"
#include "irq.h"

#define HEAP_BASE  0xFFFFA00000000000ULL   // HHDM ve kernel'den uzak, ayrı bir PML4 girişi
#define HEAP_MAX   (1ULL << 30)            // en fazla 1 GiB
#define MAGIC_USED 0xA11CA7EDu
#define MAGIC_FREE 0xF4EEB10Cu
#define ALIGN      16
#define MIN_SPLIT  32                      // bundan küçük artık parçalar bölünmez

struct block {
    uint64_t size;          // veri boyutu (başlık hariç), ALIGN'ın katı
    struct block *prev;     // adres sırasında önceki blok (ilk blokta NULL)
    uint32_t magic;
    uint32_t _pad;
    uint64_t _pad2;         // başlığı 32 bayta tamamla: veri 16 bayt hizalı kalsın
};

_Static_assert(sizeof(struct block) == 32, "blok başlığı 32 bayt olmalı");

static uint64_t heap_end = HEAP_BASE;
static struct block *last_block;

static inline struct block *next_of(struct block *b) {
    uint64_t n = (uint64_t)b + sizeof(struct block) + b->size;
    return n < heap_end ? (struct block *)n : NULL;
}

// Heap henüz hiç büyümediyse (eşlenmiş sayfa yoksa) NULL
static inline struct block *first_block(void) {
    return heap_end > HEAP_BASE ? (struct block *)HEAP_BASE : NULL;
}

static inline bool is_free(struct block *b) { return b->magic == MAGIC_FREE; }

static void corrupted(struct block *b, const char *where) {
    klog_err("HEAP bozulması (%s): blok %p, magic=%x", where, (void *)b, b->magic);
}

// Heap'i en az `bytes` kadar büyütür; yeni alanı son bloğa ekler ya da yeni boş blok açar.
static bool grow(uint64_t bytes) {
    uint64_t pages = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    if (heap_end + pages * PAGE_SIZE > HEAP_BASE + HEAP_MAX) return false;

    uint64_t start = heap_end;
    for (uint64_t i = 0; i < pages; i++) {
        uint64_t phys = pmm_alloc();
        if (!phys || !vmm_map(heap_end, phys, PTE_WRITABLE)) {
            if (phys) pmm_free(phys);
            break; // eşlenebilen kadarıyla devam et
        }
        heap_end += PAGE_SIZE;
    }
    uint64_t added = heap_end - start;
    if (added == 0) return false;

    if (last_block && is_free(last_block)) {
        last_block->size += added;
    } else {
        struct block *b = (struct block *)start;
        b->size = added - sizeof(struct block);
        b->prev = last_block;
        b->magic = MAGIC_FREE;
        last_block = b;
    }
    return true;
}

static bool heap_check_locked(void);

void heap_init(void) {
    grow(16 * PAGE_SIZE); // 64 KiB ile başla
}

static void split(struct block *b, uint64_t size) {
    if (b->size < size + sizeof(struct block) + MIN_SPLIT) return;
    struct block *rest = (struct block *)((uint64_t)b + sizeof(struct block) + size);
    rest->size = b->size - size - sizeof(struct block);
    rest->prev = b;
    rest->magic = MAGIC_FREE;
    b->size = size;
    struct block *after = next_of(rest);
    if (after) after->prev = rest;
    else last_block = rest;
}

static void *kmalloc_locked(size_t size);

// Görevler arası güvenlik: heap işlemleri kısa, kesmeleri kapatarak atomik yapıyoruz
void *kmalloc(size_t size) {
    uint64_t f = irq_save();
    void *p = kmalloc_locked(size);
    irq_restore(f);
    return p;
}

static void *kmalloc_locked(size_t size) {
    if (size == 0) size = 1;
    uint64_t need = (size + ALIGN - 1) & ~(uint64_t)(ALIGN - 1);

    for (;;) {
        for (struct block *b = first_block(); b; b = next_of(b)) {
            if (b->magic != MAGIC_FREE && b->magic != MAGIC_USED) { corrupted(b, "kmalloc"); return NULL; }
            if (is_free(b) && b->size >= need) {
                split(b, need);
                b->magic = MAGIC_USED;
                return (void *)(b + 1);
            }
        }
        if (!grow(need + sizeof(struct block))) return NULL; // bellek bitti
    }
}

void *kzalloc(size_t size) {
    uint8_t *p = kmalloc(size);
    if (p) for (size_t i = 0; i < size; i++) p[i] = 0;
    return p;
}

// İki ardışık boş bloğu birleştirir (b + sonraki)
static void merge_with_next(struct block *b) {
    struct block *n = next_of(b);
    if (!n || !is_free(n)) return;
    b->size += sizeof(struct block) + n->size;
    n->magic = 0; // eski başlık artık geçersiz
    struct block *after = next_of(b);
    if (after) after->prev = b;
    else last_block = b;
}

static void kfree_locked(void *ptr);

void kfree(void *ptr) {
    uint64_t f = irq_save();
    kfree_locked(ptr);
    irq_restore(f);
}

static void kfree_locked(void *ptr) {
    if (!ptr) return;
    struct block *b = (struct block *)ptr - 1;
    if ((uint64_t)b < HEAP_BASE || (uint64_t)b >= heap_end) {
        klog_warn("kfree: heap dışı işaretçi %p", ptr);
        return;
    }
    if (b->magic == MAGIC_FREE) { klog_warn("kfree: çift serbest bırakma %p", ptr); return; }
    if (b->magic != MAGIC_USED) { corrupted(b, "kfree"); return; }

    b->magic = MAGIC_FREE;
    merge_with_next(b);
    if (b->prev && is_free(b->prev)) merge_with_next(b->prev);
}

void *krealloc(void *ptr, size_t size) {
    if (!ptr) return kmalloc(size);
    if (size == 0) { kfree(ptr); return NULL; }
    struct block *b = (struct block *)ptr - 1;
    if (b->size >= size) return ptr;
    uint8_t *n = kmalloc(size);
    if (!n) return NULL;
    uint8_t *o = ptr;
    for (uint64_t i = 0; i < b->size; i++) n[i] = o[i];
    kfree(ptr);
    return n;
}

void heap_get_stats(struct heap_stats *out) {
    uint64_t f = irq_save();
    *out = (struct heap_stats){ .mapped_bytes = heap_end - HEAP_BASE };
    for (struct block *b = first_block(); b; b = next_of(b)) {
        out->blocks++;
        if (is_free(b)) { out->free_bytes += b->size; out->free_blocks++; }
        else out->used_bytes += b->size;
    }
    irq_restore(f);
}

bool heap_check(void) {
    uint64_t f = irq_save();
    bool ok = heap_check_locked();
    irq_restore(f);
    return ok;
}

static bool heap_check_locked(void) {
    struct block *prev = NULL;
    for (struct block *b = first_block(); b; b = next_of(b)) {
        if (b->magic != MAGIC_FREE && b->magic != MAGIC_USED) { corrupted(b, "check"); return false; }
        if (b->prev != prev) { klog_err("HEAP: blok %p geri bağlantısı yanlış", (void *)b); return false; }
        if (prev && is_free(prev) && is_free(b)) { klog_err("HEAP: birleşmemiş boş bloklar %p", (void *)b); return false; }
        prev = b;
    }
    if (prev != last_block) { klog_err("HEAP: son blok kaydı yanlış"); return false; }
    return true;
}
