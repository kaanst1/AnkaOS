// Kullanıcı programları: ELF yükleyici, adres alanı kurulumu, ring 3'e geçiş ve çıkış.
#include <stddef.h>
#include "process.h"
#include "vfs.h"
#include "mm.h"
#include "gdt.h"
#include "irq.h"
#include "kprintf.h"
#include "handle.h"
#include "memops.h"

extern void enter_user(uint64_t rip, uint64_t rsp, uint64_t argc, uint64_t argv) __attribute__((noreturn));

// ---- ELF64 -----------------------------------------------------------------

struct elf64_ehdr {
    uint8_t  ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} __attribute__((packed));

struct elf64_phdr {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
} __attribute__((packed));

#define PT_LOAD 1
#define PF_W    2
#define ET_EXEC 2
#define EM_X86_64 62

// Bir adres alanındaki sanal adrese (o alan yüklü değilken) yazabilmek için fiziksel karşılığı
static uint8_t *user_page_ptr(uint64_t space, uint64_t virt, uint64_t flags) {
    // Sayfa yoksa oluştur
    uint64_t *pml4 = phys_to_virt(space);
    uint64_t *t = pml4;
    for (int level = 3; level > 0; level--) {
        uint64_t idx = (virt >> (12 + 9 * level)) & 511;
        if (!(t[idx] & PTE_PRESENT)) {
            uint64_t p = pmm_alloc();
            if (!p) return NULL;
            memset(phys_to_virt(p), 0, PAGE_SIZE);
            t[idx] = p | PTE_PRESENT | PTE_WRITABLE | PTE_USER;
        }
        t = phys_to_virt(t[idx] & 0x000FFFFFFFFFF000ULL);
    }
    uint64_t idx = (virt >> 12) & 511;
    if (!(t[idx] & PTE_PRESENT)) {
        uint64_t p = pmm_alloc();
        if (!p) return NULL;
        memset(phys_to_virt(p), 0, PAGE_SIZE);
        t[idx] = p | PTE_PRESENT | PTE_USER | flags;
    } else {
        t[idx] |= flags;   // aynı sayfayı paylaşan bölümlerden biri yazılabilirse sayfa yazılabilir
    }
    return (uint8_t *)phys_to_virt(t[idx] & 0x000FFFFFFFFFF000ULL) + (virt & (PAGE_SIZE - 1));
}

static const char *load_elf(uint64_t space, const uint8_t *img, uint64_t size, uint64_t *entry, uint64_t *end) {
    const struct elf64_ehdr *eh = (const void *)img;
    if (size < sizeof *eh || img[0] != 0x7F || img[1] != 'E' || img[2] != 'L' || img[3] != 'F')
        return "ELF dosyası değil";
    if (img[4] != 2 || img[5] != 1) return "64-bit little-endian ELF değil";
    if (eh->machine != EM_X86_64 || eh->type != ET_EXEC) return "x86_64 çalıştırılabilir değil";
    if (eh->phoff + (uint64_t)eh->phnum * sizeof(struct elf64_phdr) > size) return "bozuk program başlıkları";

    for (int i = 0; i < eh->phnum; i++) {
        const struct elf64_phdr *ph = (const void *)(img + eh->phoff + (uint64_t)i * eh->phentsize);
        if (ph->type != PT_LOAD || ph->memsz == 0) continue;
        if (ph->offset + ph->filesz > size || ph->filesz > ph->memsz) return "bozuk bölüm";
        if (ph->vaddr < 0x1000 || ph->vaddr + ph->memsz > 0x0000700000000000ULL) return "geçersiz yükleme adresi";
        uint64_t flags = (ph->flags & PF_W) ? PTE_WRITABLE : 0;
        if (ph->vaddr + ph->memsz > *end) *end = ph->vaddr + ph->memsz;
        // Bölümü sayfa sayfa kopyala (sayfa sınırlarını user_page_ptr halleder); yeni sayfalar zaten
        // sıfır, geri kalanı (.bss) kopyalanmaz
        for (uint64_t off = 0; off < ph->memsz; ) {
            uint64_t va = ph->vaddr + off;
            uint8_t *dst = user_page_ptr(space, va, flags);
            if (!dst) return "bellek yetersiz";
            uint64_t chunk = PAGE_SIZE - (va & (PAGE_SIZE - 1));
            if (chunk > ph->memsz - off) chunk = ph->memsz - off;
            if (off < ph->filesz) {
                uint64_t c = ph->filesz - off < chunk ? ph->filesz - off : chunk;
                memcpy(dst, img + ph->offset + off, c);
                if (c < chunk) memset(dst + c, 0, chunk - c);   // aynı sayfayı paylaşan önceki bölüm yazmış olabilir
            } else memset(dst, 0, chunk);
            off += chunk;
        }
    }
    *entry = eh->entry;
    return NULL;
}

// ---- başlatma ----------------------------------------------------------------

struct start_info {
    uint64_t space, entry, rsp, argc, argv;
};

static void process_start(void *arg) {
    struct start_info si = *(struct start_info *)arg;
    kfree(arg);
    struct task *t = task_current();
    uint64_t f = irq_save();
    t->space = si.space;
    t->is_user = true;
    vmm_space_activate(si.space);
    gdt_set_kernel_stack(t->kstack_top);
    irq_restore(f);
    bkl_unlock();          // ring 3'te çekirdek kilidi tutulmaz (diğer işlemciler kernel'e girebilsin)
    enter_user(si.entry, si.rsp, si.argc, si.argv);
}

struct task *process_spawn(const char *path, int argc, char **argv, void *cwd,
                           struct proc_status *status, const char **err,
                           struct task *io_from, int in_h, int out_h) {
    struct vnode *f;
    if (vfs_resolve(cwd, path, &f) != VFS_OK || f->type != VFS_FILE) { *err = "program bulunamadı"; return NULL; }

    uint8_t *img = kmalloc(f->size ? f->size : 1);
    if (!img) { *err = "bellek yetersiz"; return NULL; }
    int64_t n = vfs_read(f, 0, img, f->size);
    uint64_t space = vmm_space_create();
    if (!space) { kfree(img); *err = "bellek yetersiz"; return NULL; }

    uint64_t entry = 0, image_end = 0;
    *err = load_elf(space, img, (uint64_t)(n > 0 ? n : 0), &entry, &image_end);
    kfree(img);

    // Kullanıcı stack'i; en üst sayfaya argümanlar: önce metinler, altında argv[] dizisi
    uint64_t argv_ptr = 0, rsp = USER_STACK_TOP;
    if (!*err) {
        for (int i = 1; i <= USER_STACK_PAGES; i++)
            if (!user_page_ptr(space, USER_STACK_TOP - (uint64_t)i * PAGE_SIZE, PTE_WRITABLE)) *err = "bellek yetersiz";
    }
    if (!*err) {
        if (argc > USER_MAX_ARGS) argc = USER_MAX_ARGS;
        uint64_t page_base = USER_STACK_TOP - PAGE_SIZE;
        uint8_t *page = user_page_ptr(space, page_base, PTE_WRITABLE);
        uint64_t pos = PAGE_SIZE;
        uint64_t ptrs[USER_MAX_ARGS + 1];
        for (int i = argc - 1; i >= 0; i--) {
            uint64_t len = 0;
            while (argv[i][len]) len++;
            if (len + 1 > pos - 512) { *err = "argümanlar çok uzun"; break; }   // argv[] için yer kalsın
            pos -= len + 1;
            for (uint64_t k = 0; k <= len; k++) page[pos + k] = (uint8_t)argv[i][k];
            ptrs[i] = page_base + pos;
        }
        ptrs[argc] = 0;
        pos &= ~15ULL;
        pos -= (uint64_t)(argc + 1) * 8;
        pos &= ~15ULL;
        for (int i = 0; i <= argc; i++) ((uint64_t *)(page + pos))[i] = ptrs[i];
        argv_ptr = page_base + pos;
        rsp = argv_ptr - 16;
    }

    struct start_info *si = *err ? NULL : kmalloc(sizeof *si);
    if (!*err && !si) *err = "bellek yetersiz";
    if (*err) { vmm_space_destroy(space); return NULL; }
    *si = (struct start_info){ space, entry, rsp, (uint64_t)argc, argv_ptr };

    // Program adı: yolun son bileşeni
    const char *name = path;
    for (const char *p = path; *p; p++) if (*p == '/' && p[1]) name = p + 1;

    status->done = false;
    status->code = 0;
    status->orphaned = false;
    struct task *t = task_create_suspended(name, process_start, si, true);
    if (!t) { kfree(si); vmm_space_destroy(space); *err = "görev oluşturulamadı"; return NULL; }
    status->pid = t->id;
    t->cwd = cwd;
    t->status = status;
    // Kullanıcı heap'i programın son bölümünden sonraki sayfa sınırında başlar (sbrk)
    t->brk_start = t->brk_end = (image_end + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    // Standart giriş/çıkış: ebeveynin verdiği pipe uçları (çocuk çalışmaya başlamadan önce)
    if (io_from && in_h >= 0) t->stdin_h = handle_dup_to(io_from, in_h, t);
    // Giriş verilmediyse ebeveynin girişini devralır (boru hattındaki betik/alt kabuğun programları)
    else if (io_from && io_from->stdin_h >= 0) t->stdin_h = handle_dup_to(io_from, io_from->stdin_h, t);
    if (io_from && out_h >= 0) t->stdout_h = handle_dup_to(io_from, out_h, t);
    // Çıktı verilmediyse ebeveynin çıktısını devralır (kabuk $(komut) ya da yönlendirilmiş betik içinden)
    else if (io_from && io_from->stdout_h >= 0) t->stdout_h = handle_dup_to(io_from, io_from->stdout_h, t);
    if (t->stdin_h < -1) t->stdin_h = -1;
    if (t->stdout_h < -1) t->stdout_h = -1;
    // Standart hata ebeveynden devralınır (kabuk "2> dosya" / "2>&1" için kendi stderr'ini ayarlayıp başlatır)
    if (io_from && io_from->stderr_h >= 0) t->stderr_h = handle_dup_to(io_from, io_from->stderr_h, t);
    else if (io_from && io_from->stderr_h == -2) t->stderr_h = -2;
    if (t->stderr_h < -2) t->stderr_h = -1;
    // Ortam değişkenleri ebeveynden kopyalanır
    if (io_from && io_from->env_len) {
        t->env = kmalloc(io_from->env_len);
        if (t->env) {
            for (uint32_t i = 0; i < io_from->env_len; i++) t->env[i] = io_from->env[i];
            t->env_len = io_from->env_len;
        }
    }
    task_resume(t);
    return t;
}

void process_exit(int code) {
    struct task *t = task_current();
    // Açık bağlantı ve pipe uçlarını kapat (TCP kapanışı biraz bekleyebilir: kesmeler açık olmalı)
    __asm__ volatile ("sti");
    handle_close_all(t);
    irq_disable();
    uint64_t space = t->space;
    // Önce kernel adres alanına geç, sonra programın sayfalarını serbest bırak
    t->space = 0;
    t->is_user = false;
    vmm_space_activate(vmm_kernel_space());
    if (space) vmm_space_destroy(space);

    // Beklenmemiş çocuklar: bitmişlerin kaydını sil, sürenleri sahipsiz bırak
    for (struct proc_status *c = t->children; c; ) {
        struct proc_status *nx = c->next;
        if (c->done) kfree(c);
        else c->orphaned = true;
        c = nx;
    }
    t->children = NULL;

    // Kendi durumunu bildir (ebeveyn yoksa kaydı kendimiz siliyoruz)
    struct proc_status *st = t->status;
    t->status = NULL;
    if (st) {
        st->code = code;
        if (st->orphaned) kfree(st);
        else {
            st->done = true;
            // Ebeveyn çocuk bekliyorsa (wait, boru hattı) yoklama aralığını beklemesin
            if (st->parent && st->parent->wake_on_child) task_wake(st->parent);
        }
    }
    task_exit();
}
