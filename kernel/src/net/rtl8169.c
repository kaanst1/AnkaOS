// Realtek RTL8111/8168/8169 gigabit ağ kartı (bugünkü masaüstü anakartların çoğunda bu var).
//
// NOT: QEMU bu kartı taklit edemediği için bu sürücü sadece datasheet'e göre yazıldı, gerçek
// kartta denenmedi. Linux'un r8169 sürücüsü bazı yonga sürümleri için ek PHY ayarları yapar;
// burada sadece ortak çekirdek kurulum var.
//
// Halkalar: 16 baytlık descriptor'lar (opts1: OWN/EOR/FS/LS/uzunluk, opts2, adres). OWN=1 olan
// yuva kartındır. Alma yuvaları baştan karta verilir; kart çerçeveyi yazıp OWN'u 0 yapar.
#include <stddef.h>
#include "net.h"
#include "pci.h"
#include "mm.h"
#include "sched.h"
#include "timer.h"
#include "format.h"

#define R_IDR0    0x00
#define R_TNPDS   0x20      // gönderme halkası (normal öncelik)
#define R_CR      0x37
#define R_TPPOLL  0x38
#define R_IMR     0x3C
#define R_ISR     0x3E
#define R_TCR     0x40
#define R_RCR     0x44
#define R_9346CR  0x50
#define R_PHYSTAT 0x6C
#define R_RMS     0xDA
#define R_CPCR    0xE0
#define R_RDSAR   0xE4
#define R_MTPS    0xEC

#define CR_RST 0x10
#define CR_RE  0x08
#define CR_TE  0x04

#define OWN (1u << 31)
#define EOR (1u << 30)
#define FS  (1u << 29)
#define LS  (1u << 28)

#define RX_N 256
#define TX_N 64
#define BUF 2048

struct desc { uint32_t opts1, opts2; uint64_t addr; };

static volatile uint8_t *regs;
static volatile struct desc *rx, *tx;
static uint8_t *rx_buf[RX_N], *tx_buf[TX_N];
static int rx_cur, tx_cur;
static struct rmutex tx_mutex;

static inline uint8_t  r8(uint32_t o)  { return *(volatile uint8_t *)(regs + o); }
static inline uint32_t r32(uint32_t o) { return *(volatile uint32_t *)(regs + o); }
static inline void w8(uint32_t o, uint8_t v)   { *(volatile uint8_t *)(regs + o) = v; }
static inline void w16(uint32_t o, uint16_t v) { *(volatile uint16_t *)(regs + o) = v; }
static inline void w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(regs + o) = v; }

static bool alloc_bufs(uint8_t **bufs, int n, volatile struct desc *ring, bool for_rx) {
    for (int i = 0; i < n; i += 2) {
        uint64_t p = pmm_alloc();
        if (!p) return false;
        for (int k = 0; k < 2 && i + k < n; k++) {
            bufs[i + k] = (uint8_t *)phys_to_virt(p) + k * BUF;
            ring[i + k].addr = p + (uint64_t)k * BUF;
            ring[i + k].opts2 = 0;
            uint32_t eor = i + k == n - 1 ? EOR : 0;
            ring[i + k].opts1 = for_rx ? (OWN | eor | BUF) : eor;
        }
    }
    return true;
}

static bool send(const void *frame, size_t len) {
    if (len > 1514 || len < 14) return false;
    rmutex_lock(&tx_mutex);
    volatile struct desc *dsc = &tx[tx_cur];
    for (uint64_t end = timer_ticks() + 100; dsc->opts1 & OWN; ) {
        if (timer_ticks() > end) { rmutex_unlock(&tx_mutex); return false; }
        task_yield();
    }
    uint8_t *b = tx_buf[tx_cur];
    for (size_t i = 0; i < len; i++) b[i] = ((const uint8_t *)frame)[i];
    size_t padded = len < 60 ? 60 : len;
    for (size_t i = len; i < padded; i++) b[i] = 0;
    uint32_t eor = tx_cur == TX_N - 1 ? EOR : 0;
    __asm__ volatile ("" ::: "memory");
    dsc->opts1 = OWN | eor | FS | LS | (uint32_t)padded;
    w8(R_TPPOLL, 0x40);                               // normal öncelikli kuyruğu kontrol et
    tx_cur = (tx_cur + 1) % TX_N;
    net_cfg.tx_packets++;
    net_cfg.tx_bytes += padded;
    rmutex_unlock(&tx_mutex);
    return true;
}

static int poll(frame_handler_t handler) {
    int n = 0;
    while (!(rx[rx_cur].opts1 & OWN) && n < RX_N) {
        volatile struct desc *dsc = &rx[rx_cur];
        uint32_t o = dsc->opts1;
        uint32_t len = o & 0x3FFF;
        bool ok = (o & FS) && (o & LS) && !(o & (1u << 21)) && len >= 18;   // tek parça, hata yok (RES)
        if (ok) {
            net_cfg.rx_packets++;
            net_cfg.rx_bytes += len - 4;
            handler(rx_buf[rx_cur], len - 4);          // uzunluk CRC dahil
        } else {
            net_cfg.rx_dropped++;
        }
        dsc->opts2 = 0;
        __asm__ volatile ("" ::: "memory");
        dsc->opts1 = OWN | (rx_cur == RX_N - 1 ? EOR : 0) | BUF;   // yuvayı karta geri ver
        rx_cur = (rx_cur + 1) % RX_N;
        n++;
    }
    if (n) w16(R_ISR, 0xFFFF);
    return n;
}

static bool link_up(void) { return r8(R_PHYSTAT) & 0x02; }

bool rtl8169_init(struct nic_ops *ops) {
    static const uint16_t ids[] = { 0x8161, 0x8168, 0x8169, 0x8136, 0x8125 };
    const struct pci_device *d = NULL;
    for (int i = 0; i < pci_count() && !d; i++) {
        const struct pci_device *p = pci_get(i);
        if (p->vendor != 0x10EC) continue;
        for (size_t k = 0; k < sizeof ids / sizeof ids[0]; k++) if (p->device == ids[k]) d = p;
    }
    if (!d) return false;
    if (d->device == 0x8125) return false;            // RTL8125 (2.5G) farklı bir yonga: desteklenmiyor
    // Register'lar ilk bellek BAR'ında (genelde BAR2; BAR0 I/O portları)
    uint64_t phys = 0;
    for (int b = 0; b < 6 && !phys; b++) {
        uint32_t v = pci_read32(d, (uint8_t)(0x10 + b * 4));
        if (v & 1) continue;                          // I/O
        phys = v & ~0xFULL;
        if ((v & 0x6) == 0x4) { phys |= (uint64_t)pci_read32(d, (uint8_t)(0x14 + b * 4)) << 32; b++; }
    }
    if (!phys) return false;
    regs = vmm_map_mmio(phys, 0x1000);
    if (!regs) return false;
    pci_enable_bus_master(d);

    w8(R_CR, CR_RST);
    for (uint64_t end = timer_ticks() + 100; (r8(R_CR) & CR_RST) && timer_ticks() < end; ) task_yield();
    if (r8(R_CR) & CR_RST) return false;
    for (int i = 0; i < 6; i++) net_cfg.mac[i] = r8(R_IDR0 + (uint32_t)i);

    uint64_t ring = pmm_alloc();                      // RX: 256 x 16 = 4 KiB (bir sayfa)
    uint64_t tring = pmm_alloc();                     // TX: 64 x 16 = 1 KiB
    if (!ring || !tring) return false;
    rx = phys_to_virt(ring);
    tx = phys_to_virt(tring);
    for (int i = 0; i < RX_N; i++) rx[i] = (struct desc){ 0 };
    for (int i = 0; i < TX_N; i++) tx[i] = (struct desc){ 0 };
    if (!alloc_bufs(rx_buf, RX_N, rx, true) || !alloc_bufs(tx_buf, TX_N, tx, false)) return false;

    w8(R_9346CR, 0xC0);                               // yapılandırma kilidini aç
    w16(R_CPCR, 0x0000);
    w32(R_RCR, 0x0000E70F);                           // eşik yok, sınırsız DMA, yayın/çoklu/fiziksel/hepsi
    w8(R_CR, CR_TE);                                  // TCR'den önce gönderici açık olmalı
    w32(R_TCR, 0x03000700);                           // standart IFG, sınırsız DMA
    w16(R_RMS, BUF);
    w8(R_MTPS, 0x3B);
    w32(R_TNPDS, (uint32_t)tring);
    w32(R_TNPDS + 4, (uint32_t)(tring >> 32));
    w32(R_RDSAR, (uint32_t)ring);
    w32(R_RDSAR + 4, (uint32_t)(ring >> 32));
    w16(R_IMR, 0);                                    // kesme yok
    w16(R_ISR, 0xFFFF);
    w8(R_CR, CR_RE | CR_TE);
    w8(R_9346CR, 0x00);                               // kilitle
    rx_cur = tx_cur = 0;

    ksnprintf(net_cfg.nic_name, sizeof net_cfg.nic_name, "Realtek %04x (r8169)", d->device);
    for (uint64_t end = timer_ticks() + 3000; timer_ticks() < end && !link_up(); ) task_sleep_ms(20);  // gigabit anlaşması yavaş
    net_cfg.up = link_up();
    ops->send = send;
    ops->poll = poll;
    ops->link_up = link_up;
    return true;
}
