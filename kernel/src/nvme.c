// NVMe (PCIe SSD) sürücüsü.
//
// NVMe, komutları bellekteki kuyruklarla alır: biz "gönderim kuyruğu"na (SQ) 64 baytlık komut
// yazıp kapı zilini (doorbell) çalarız, denetleyici işi bitirince "tamamlanma kuyruğu"na (CQ)
// 16 baytlık bir kayıt bırakır. Kaydın yeni olduğu "faz" bitinden anlaşılır (kuyruk her başa
// sardığında beklenen faz tersine döner).
//   kuyruk 0: yönetim (Identify, kuyruk oluşturma)    kuyruk 1: okuma/yazma
// Veri tamponları PRP ile verilir: ilk sayfa PRP1'de, iki sayfadan fazlaysa PRP2 bir sayfa
// adresi listesini gösterir. Kesme kullanılmıyor: tamamlanma beklenirken CPU diğer görevlere
// bırakılır.
//
// Disk katmanı 512 baytlık sektörlerle konuşur. Ad alanı 4096 baytlık bloklarla
// biçimlendirilmişse okuma/yazma bloklara çevrilir (hizasız yazma: oku-değiştir-yaz).
#include <stddef.h>
#include "nvme.h"
#include "disk.h"
#include "pci.h"
#include "mm.h"
#include "sched.h"
#include "timer.h"
#include "kprintf.h"

#define memset __builtin_memset
#define memcpy __builtin_memcpy

#define REG_CAP   0x00
#define REG_VS    0x08
#define REG_INTMS 0x0C
#define REG_CC    0x14
#define REG_CSTS  0x1C
#define REG_AQA   0x24
#define REG_ASQ   0x28
#define REG_ACQ   0x30

#define OP_ADMIN_CREATE_SQ 0x01
#define OP_ADMIN_CREATE_CQ 0x05
#define OP_ADMIN_IDENTIFY  0x06
#define OP_WRITE 0x01
#define OP_READ  0x02
#define OP_FLUSH 0x00

#define QDEPTH 64                  // her kuyrukta 64 giriş (SQ: 4 KiB, CQ: 1 KiB)
#define XFER_PAGES 32              // bir komutta en fazla 128 KiB
#define MAX_CTRL 2
#define MAX_NS 4

struct sqe {
    uint32_t cdw0, nsid, rsvd[2];
    uint64_t mptr, prp1, prp2;
    uint32_t cdw10, cdw11, cdw12, cdw13, cdw14, cdw15;
};
struct cqe { uint32_t dw0, dw1; uint16_t sq_head, sq_id, cid, status; };

struct queue {
    volatile struct sqe *sq;
    volatile struct cqe *cq;
    uint64_t sq_phys, cq_phys;
    uint16_t sq_tail, cq_head, cid;
    uint8_t phase;
    int qid;
};

struct nvme_ctrl {
    volatile uint8_t *regs;
    uint32_t dstrd;                 // kapı zili aralığı: 4 << dstrd bayt
    struct queue admin, io;
    uint64_t data_phys[XFER_PAGES]; // aktarım tamponu (sayfalar bitişik olmak zorunda değil)
    uint64_t prp_list_phys;
    uint64_t *prp_list;
    uint32_t max_pages;             // MDTS sınırı (sayfa)
    struct rmutex lock;
    char model[41];
};

struct nvme_ns {
    struct nvme_ctrl *c;
    uint32_t nsid;
    uint32_t block;                 // blok boyu (512 / 4096)
    uint64_t blocks;
};

static struct nvme_ctrl ctrls[MAX_CTRL];
static struct nvme_ns nss[MAX_NS];
static int ctrl_count, ns_count;

static inline uint32_t rd32(struct nvme_ctrl *c, uint32_t off) { return *(volatile uint32_t *)(c->regs + off); }
static inline void wr32(struct nvme_ctrl *c, uint32_t off, uint32_t v) { *(volatile uint32_t *)(c->regs + off) = v; }
static inline uint64_t rd64(struct nvme_ctrl *c, uint32_t off) {
    return rd32(c, off) | (uint64_t)rd32(c, off + 4) << 32;
}
static inline void wr64(struct nvme_ctrl *c, uint32_t off, uint64_t v) {
    wr32(c, off, (uint32_t)v);
    wr32(c, off + 4, (uint32_t)(v >> 32));
}

static uint64_t alloc_page(void **virt) {
    uint64_t p = pmm_alloc();
    *virt = p ? phys_to_virt(p) : NULL;
    if (p) memset(*virt, 0, PAGE_SIZE);
    return p;
}

static bool queue_init(struct queue *q, int qid) {
    void *v;
    q->sq_phys = alloc_page(&v); q->sq = v;
    q->cq_phys = alloc_page(&v); q->cq = v;
    q->sq_tail = q->cq_head = q->cid = 0;
    q->phase = 1;
    q->qid = qid;
    return q->sq_phys && q->cq_phys;
}

static void wait_ticks(uint64_t ms) {
    for (uint64_t end = timer_ticks() + ms; timer_ticks() < end; ) task_yield();
}

// Komutu gönderir ve tamamlanmasını bekler. Durum kodunu döner (0 = başarılı, -1 = zaman aşımı).
static int submit(struct nvme_ctrl *c, struct queue *q, struct sqe *cmd, uint32_t *dw0) {
    uint16_t cid = q->cid++;
    cmd->cdw0 = (cmd->cdw0 & 0xFFFF) | ((uint32_t)cid << 16);
    volatile struct sqe *slot = &q->sq[q->sq_tail];
    *(struct sqe *)slot = *cmd;
    q->sq_tail = (uint16_t)((q->sq_tail + 1) % QDEPTH);
    __asm__ volatile ("mfence" ::: "memory");
    wr32(c, 0x1000 + (2 * q->qid) * (4u << c->dstrd), q->sq_tail);

    uint64_t end = timer_ticks() + 5000;
    for (;;) {
        volatile struct cqe *e = &q->cq[q->cq_head];
        uint16_t st = e->status;
        if ((st & 1) == q->phase) {
            __asm__ volatile ("" ::: "memory");
            uint16_t got = e->cid;
            if (dw0) *dw0 = e->dw0;
            if (++q->cq_head == QDEPTH) { q->cq_head = 0; q->phase ^= 1; }
            wr32(c, 0x1000 + (2 * q->qid + 1) * (4u << c->dstrd), q->cq_head);
            if (got == cid) return (st >> 1) & 0x7FFF;
            continue;                               // (eş zamanlı komut yok; olmamalı)
        }
        if (timer_ticks() > end) return -1;
        task_yield();
    }
}

// Tampon sayfalarını PRP1/PRP2'ye yerleştirir
static void set_prps(struct nvme_ctrl *c, struct sqe *cmd, uint32_t pages) {
    cmd->prp1 = c->data_phys[0];
    if (pages == 2) cmd->prp2 = c->data_phys[1];
    else if (pages > 2) {
        for (uint32_t i = 1; i < pages; i++) c->prp_list[i - 1] = c->data_phys[i];
        cmd->prp2 = c->prp_list_phys;
    }
}

static int identify(struct nvme_ctrl *c, uint32_t cns, uint32_t nsid) {
    struct sqe cmd = { 0 };
    cmd.cdw0 = OP_ADMIN_IDENTIFY;
    cmd.nsid = nsid;
    cmd.prp1 = c->data_phys[0];
    cmd.cdw10 = cns;
    return submit(c, &c->admin, &cmd, NULL);
}

static inline uint8_t *data_page(struct nvme_ctrl *c, uint32_t i) { return phys_to_virt(c->data_phys[i]); }

static void copy_out(struct nvme_ctrl *c, uint32_t off, uint8_t *dst, uint32_t len) {
    while (len) {
        uint32_t pg = off / PAGE_SIZE, po = off % PAGE_SIZE, n = (uint32_t)PAGE_SIZE - po;
        if (n > len) n = len;
        memcpy(dst, data_page(c, pg) + po, n);
        dst += n; off += n; len -= n;
    }
}
static void copy_in(struct nvme_ctrl *c, uint32_t off, const uint8_t *src, uint32_t len) {
    while (len) {
        uint32_t pg = off / PAGE_SIZE, po = off % PAGE_SIZE, n = (uint32_t)PAGE_SIZE - po;
        if (n > len) n = len;
        memcpy(data_page(c, pg) + po, src, n);
        src += n; off += n; len -= n;
    }
}

// Blok cinsinden ham aktarım: veri c->data_phys sayfalarında
static bool io_blocks(struct nvme_ns *ns, uint64_t blba, uint32_t nblocks, bool write) {
    struct nvme_ctrl *c = ns->c;
    struct sqe cmd = { 0 };
    cmd.cdw0 = write ? OP_WRITE : OP_READ;
    cmd.nsid = ns->nsid;
    set_prps(c, &cmd, (uint32_t)((nblocks * ns->block + PAGE_SIZE - 1) / PAGE_SIZE));
    cmd.cdw10 = (uint32_t)blba;
    cmd.cdw11 = (uint32_t)(blba >> 32);
    cmd.cdw12 = nblocks - 1;
    return submit(c, &c->io, &cmd, NULL) == 0;
}

// Disk katmanının çağırdığı fonksiyon: 512 baytlık sektörler
static bool nvme_rw(int idx, uint64_t lba, uint32_t count, void *buf, bool write) {
    struct nvme_ns *ns = &nss[idx];
    struct nvme_ctrl *c = ns->c;
    uint32_t spb = ns->block / SECTOR_SIZE;          // blok başına sektör (1 ya da 8)
    uint32_t max_blocks = c->max_pages * (uint32_t)PAGE_SIZE / ns->block;
    uint8_t *p = buf;
    bool ok = true;
    rmutex_lock(&c->lock);
    while (count && ok) {
        uint64_t blba = lba / spb;
        uint32_t skip = (uint32_t)(lba % spb);       // ilk bloğun içindeki sektör ofseti
        uint32_t nblocks = (skip + count + spb - 1) / spb;
        if (nblocks > max_blocks) nblocks = max_blocks;
        uint32_t secs = nblocks * spb - skip;
        if (secs > count) secs = count;
        uint32_t off = skip * SECTOR_SIZE, bytes = secs * SECTOR_SIZE;
        if (write) {
            // Blok kısmen yazılacaksa önce mevcut içeriği oku (oku-değiştir-yaz)
            if ((skip || (skip + secs) % spb) && !io_blocks(ns, blba, nblocks, false)) { ok = false; break; }
            copy_in(c, off, p, bytes);
            ok = io_blocks(ns, blba, nblocks, true);
        } else {
            ok = io_blocks(ns, blba, nblocks, false);
            if (ok) copy_out(c, off, p, bytes);
        }
        lba += secs;
        count -= secs;
        p += bytes;
    }
    if (ok && write) {                              // SSD'nin yazma önbelleğini boşalt (elektrik kesilirse kaybolmasın)
        struct sqe cmd = { 0 };
        cmd.cdw0 = OP_FLUSH;
        cmd.nsid = ns->nsid;
        ok = submit(c, &c->io, &cmd, NULL) == 0;
    }
    rmutex_unlock(&c->lock);
    return ok;
}

static bool ctrl_init(struct nvme_ctrl *c, const struct pci_device *d) {
    pci_enable_bus_master(d);
    uint32_t bar0 = pci_read32(d, 0x10);
    uint64_t phys = bar0 & ~0xFULL;
    if ((bar0 & 0x6) == 0x4) phys |= (uint64_t)pci_read32(d, 0x14) << 32;
    c->regs = vmm_map_mmio(phys, 0x2000);
    if (!c->regs) return false;

    uint64_t cap = rd64(c, REG_CAP);
    c->dstrd = (uint32_t)((cap >> 32) & 0xF);
    uint64_t timeout = ((cap >> 24) & 0xFF) * 500 + 500;   // CAP.TO: 500 ms birimleri
    if (((cap >> 48) & 0xF) > 0) return false;             // en küçük sayfa 4 KiB'tan büyük: desteklenmiyor
    if (!(cap & (1ULL << 37))) return false;               // NVM komut seti yok

    // Kapat, kapanmasını bekle
    wr32(c, REG_CC, rd32(c, REG_CC) & ~1u);
    uint64_t end = timer_ticks() + timeout;
    while ((rd32(c, REG_CSTS) & 1) && timer_ticks() < end) wait_ticks(1);
    if (rd32(c, REG_CSTS) & 1) return false;

    if (!queue_init(&c->admin, 0) || !queue_init(&c->io, 1)) return false;
    for (int i = 0; i < XFER_PAGES; i++) {
        void *v;
        if (!(c->data_phys[i] = alloc_page(&v))) return false;
    }
    void *v;
    c->prp_list_phys = alloc_page(&v);
    c->prp_list = v;
    if (!c->prp_list_phys) return false;

    wr32(c, REG_INTMS, 0xFFFFFFFF);                        // kesme yok
    wr32(c, REG_AQA, ((QDEPTH - 1) << 16) | (QDEPTH - 1));
    wr64(c, REG_ASQ, c->admin.sq_phys);
    wr64(c, REG_ACQ, c->admin.cq_phys);
    wr32(c, REG_CC, (6u << 16) | (4u << 20) | 1);         // SQ girişi 64 B, CQ girişi 16 B, aç
    end = timer_ticks() + timeout;
    while (!(rd32(c, REG_CSTS) & 1) && timer_ticks() < end) {
        if (rd32(c, REG_CSTS) & 2) return false;           // ölümcül hata
        wait_ticks(1);
    }
    if (!(rd32(c, REG_CSTS) & 1)) return false;

    // Denetleyiciyi tanı: model, en büyük aktarım, ad alanı sayısı
    if (identify(c, 1, 0) != 0) return false;
    uint8_t *id = data_page(c, 0);
    for (int i = 0; i < 40; i++) c->model[i] = (char)id[24 + i];
    int n = 40;
    while (n > 0 && c->model[n - 1] == ' ') n--;
    c->model[n] = 0;
    uint8_t mdts = id[77];
    c->max_pages = XFER_PAGES;
    if (mdts && mdts < 6 && (1u << mdts) < c->max_pages) c->max_pages = 1u << mdts;
    uint32_t nn = id[516] | id[517] << 8 | id[518] << 16 | (uint32_t)id[519] << 24;

    // G/Ç kuyrukları: önce tamamlanma, sonra gönderim
    struct sqe cmd = { 0 };
    cmd.cdw0 = OP_ADMIN_CREATE_CQ;
    cmd.prp1 = c->io.cq_phys;
    cmd.cdw10 = ((QDEPTH - 1) << 16) | 1;
    cmd.cdw11 = 1;                                         // fiziksel bitişik, kesme yok
    if (submit(c, &c->admin, &cmd, NULL) != 0) return false;
    memset(&cmd, 0, sizeof cmd);
    cmd.cdw0 = OP_ADMIN_CREATE_SQ;
    cmd.prp1 = c->io.sq_phys;
    cmd.cdw10 = ((QDEPTH - 1) << 16) | 1;
    cmd.cdw11 = (1u << 16) | 1;                            // CQ 1'e bağlı, bitişik
    if (submit(c, &c->admin, &cmd, NULL) != 0) return false;

    // Ad alanları (namespace): her biri ayrı bir disk
    for (uint32_t nsid = 1; nsid <= nn && nsid <= 8 && ns_count < MAX_NS; nsid++) {
        if (identify(c, 0, nsid) != 0) continue;
        uint8_t *ns = data_page(c, 0);
        uint64_t nsze = 0;
        for (int i = 7; i >= 0; i--) nsze = nsze << 8 | ns[i];
        if (!nsze) continue;
        uint8_t fmt = ns[26] & 0xF;
        uint8_t *lbaf = ns + 128 + 4 * fmt;
        uint32_t lbads = lbaf[2];
        if (lbaf[0] | lbaf[1]) continue;                   // blok başına meta veri: desteklenmiyor
        if (lbads < 9 || lbads > 12) continue;             // 512..4096 bayt
        struct nvme_ns *s = &nss[ns_count];
        s->c = c;
        s->nsid = nsid;
        s->block = 1u << lbads;
        s->blocks = nsze;
        struct disk_info info = { 0 };
        info.present = true;
        info.sectors = nsze * (s->block / SECTOR_SIZE);
        memcpy(info.model, c->model, sizeof info.model);
        info.port = (int)nsid;
        info.bus = "NVMe";
        disk_register(&info, nvme_rw, ns_count);
        ns_count++;
    }
    return true;
}

int nvme_init(void) {
    for (int i = 0; i < pci_count() && ctrl_count < MAX_CTRL; i++) {
        const struct pci_device *d = pci_get(i);
        if (d->class_code != 0x01 || d->subclass != 0x08 || d->prog_if != 0x02) continue;
        struct nvme_ctrl *c = &ctrls[ctrl_count];
        memset(c, 0, sizeof *c);
        int before = ns_count;
        if (ctrl_init(c, d)) {
            ctrl_count++;
            for (int k = before; k < ns_count; k++)
                klog_ok("NVMe: %s, ad alanı %u, %lu MiB (%u bayt blok)", c->model, nss[k].nsid,
                        nss[k].blocks * nss[k].block >> 20, nss[k].block);
        } else {
            klog_warn("NVMe denetleyici %04x:%04x başlatılamadı", d->vendor, d->device);
        }
    }
    return ns_count;
}

void nvme_debug(void (*out)(const char *line)) {
    char buf[128];
    for (int i = 0; i < ctrl_count; i++) {
        struct nvme_ctrl *c = &ctrls[i];
        uint32_t vs = rd32(c, REG_VS);
        ksnprintf(buf, sizeof buf, "NVMe %d: %s, sürüm %u.%u, CSTS=%x, en büyük aktarım %u KiB", i, c->model,
                  vs >> 16, (vs >> 8) & 0xFF, rd32(c, REG_CSTS), c->max_pages * 4);
        out(buf);
    }
}
