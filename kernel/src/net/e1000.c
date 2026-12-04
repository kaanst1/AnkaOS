// Intel e1000 / e1000e (82540EM, 82574L...) Ethernet sürücüsü, eski tip (legacy) descriptor'larla.
//
// Kart, bellekteki iki halka (ring) üzerinden çalışır: alma (RX) halkasında her descriptor boş bir
// tampon gösterir; kart gelen çerçeveyi oraya DMA ile yazıp "bitti" (DD) bitini kaldırır.
// Gönderme (TX) halkasına çerçeveyi koyup kuyruk (TDT) register'ını ilerletiriz.
// Kesme kullanmıyoruz: net görevi RX halkasını düzenli yokluyor.
#include <stddef.h>
#include "net.h"
#include "pci.h"
#include "mm.h"
#include "sched.h"
#include "timer.h"
#include "kprintf.h"

#define REG_CTRL   0x0000
#define REG_STATUS 0x0008
#define REG_ICR    0x00C0
#define REG_IMC    0x00D8
#define REG_RCTL   0x0100
#define REG_TCTL   0x0400
#define REG_TIPG   0x0410
#define REG_RDBAL  0x2800
#define REG_RDBAH  0x2804
#define REG_RDLEN  0x2808
#define REG_RDH    0x2810
#define REG_RDT    0x2818
#define REG_TDBAL  0x3800
#define REG_TDBAH  0x3804
#define REG_TDLEN  0x3808
#define REG_TDH    0x3810
#define REG_TDT    0x3818
#define REG_MTA    0x5200
#define REG_RAL0   0x5400
#define REG_RAH0   0x5404

#define CTRL_SLU   (1u << 6)
#define CTRL_RST   (1u << 26)
#define STATUS_LU  (1u << 1)
#define RCTL_EN    (1u << 1)
#define RCTL_BAM   (1u << 15)        // yayın (broadcast) çerçevelerini kabul et
#define RCTL_SECRC (1u << 26)        // CRC'yi at
#define TCTL_EN    (1u << 1)
#define TCTL_PSP   (1u << 3)

#define RX_COUNT 32
#define TX_COUNT 16
#define BUF_SIZE 2048

struct rx_desc {
    uint64_t addr;
    uint16_t length, checksum;
    volatile uint8_t status;
    uint8_t errors;
    uint16_t special;
} __attribute__((packed));

struct tx_desc {
    uint64_t addr;
    uint16_t length;
    uint8_t cso, cmd;
    volatile uint8_t status;
    uint8_t css;
    uint16_t special;
} __attribute__((packed));

#define DESC_DD  0x01
#define TX_EOP   0x01
#define TX_IFCS  0x02
#define TX_RS    0x08

static volatile uint8_t *regs;
static struct rx_desc *rx;
static struct tx_desc *tx;
static uint8_t *rx_buf[RX_COUNT], *tx_buf[TX_COUNT];
static uint32_t rx_cur, tx_cur;
static struct rmutex tx_mutex;

static inline uint32_t rd(uint32_t r) { return *(volatile uint32_t *)(regs + r); }
static inline void wr(uint32_t r, uint32_t v) { *(volatile uint32_t *)(regs + r) = v; }

// İki 2 KiB tampon bir sayfaya sığar
static bool alloc_buffers(uint8_t **bufs, uint64_t *phys, int count) {
    for (int i = 0; i < count; i += 2) {
        uint64_t p = pmm_alloc();
        if (!p) return false;
        bufs[i] = phys_to_virt(p);
        phys[i] = p;
        if (i + 1 < count) { bufs[i + 1] = bufs[i] + BUF_SIZE; phys[i + 1] = p + BUF_SIZE; }
    }
    return true;
}

static bool e1000_send(const void *frame, size_t len);
static int e1000_poll(frame_handler_t handler);
static bool e1000_link(void) { return regs && (rd(REG_STATUS) & STATUS_LU); }

bool e1000_init(struct nic_ops *ops) {
    static const uint16_t ids[] = { 0x100E, 0x100F, 0x10D3, 0x10EA, 0x153A, 0x1539 };
    const struct pci_device *d = NULL;
    for (int i = 0; i < pci_count() && !d; i++) {
        const struct pci_device *p = pci_get(i);
        if (p->vendor != 0x8086) continue;
        for (size_t k = 0; k < sizeof ids / sizeof ids[0]; k++) if (p->device == ids[k]) d = p;
    }
    if (!d) return false;
    ksnprintf(net_cfg.nic_name, sizeof net_cfg.nic_name, "Intel %04x (e1000%s)", d->device,
              d->device == 0x100E || d->device == 0x100F ? "" : "e");

    pci_enable_bus_master(d);
    uint64_t bar0 = pci_read32(d, 0x10);
    if ((bar0 & 0x6) == 0x4) bar0 |= (uint64_t)pci_read32(d, 0x14) << 32;   // 64-bit BAR
    regs = vmm_map_mmio(bar0 & ~0xFULL, 128 * 1024);
    if (!regs) return false;

    // Sıfırla, kesmeleri kapat, bağlantıyı kur
    wr(REG_IMC, 0xFFFFFFFF);
    wr(REG_CTRL, rd(REG_CTRL) | CTRL_RST);
    for (uint64_t end = timer_ticks() + 50; timer_ticks() < end && (rd(REG_CTRL) & CTRL_RST); ) task_yield();
    wr(REG_IMC, 0xFFFFFFFF);
    rd(REG_ICR);
    wr(REG_CTRL, rd(REG_CTRL) | CTRL_SLU);
    for (int i = 0; i < 128; i++) wr(REG_MTA + i * 4, 0);

    // MAC adresi (QEMU ve çoğu kart açılışta RAL0/RAH0'a yükler)
    uint32_t ral = rd(REG_RAL0), rah = rd(REG_RAH0);
    for (int i = 0; i < 4; i++) net_cfg.mac[i] = (uint8_t)(ral >> (8 * i));
    net_cfg.mac[4] = (uint8_t)rah;
    net_cfg.mac[5] = (uint8_t)(rah >> 8);
    wr(REG_RAH0, rah | (1u << 31));     // adres geçerli

    // Halkalar: descriptor'lar tek sayfada (RX 512 B, TX 256 B)
    uint64_t ring = pmm_alloc();
    if (!ring) return false;
    uint8_t *rv = phys_to_virt(ring);
    for (uint64_t i = 0; i < PAGE_SIZE; i++) rv[i] = 0;
    rx = (struct rx_desc *)rv;
    tx = (struct tx_desc *)(rv + 1024);
    uint64_t rx_phys[RX_COUNT], tx_phys[TX_COUNT];
    if (!alloc_buffers(rx_buf, rx_phys, RX_COUNT) || !alloc_buffers(tx_buf, tx_phys, TX_COUNT)) return false;
    for (int i = 0; i < RX_COUNT; i++) rx[i].addr = rx_phys[i];
    for (int i = 0; i < TX_COUNT; i++) { tx[i].addr = tx_phys[i]; tx[i].status = DESC_DD; }  // hepsi boş

    wr(REG_RDBAL, (uint32_t)ring);
    wr(REG_RDBAH, (uint32_t)(ring >> 32));
    wr(REG_RDLEN, RX_COUNT * sizeof(struct rx_desc));
    wr(REG_RDH, 0);
    wr(REG_RDT, RX_COUNT - 1);
    wr(REG_RCTL, RCTL_EN | RCTL_BAM | RCTL_SECRC);        // 2048 bayt tampon (BSIZE=00)

    wr(REG_TDBAL, (uint32_t)(ring + 1024));
    wr(REG_TDBAH, (uint32_t)((ring + 1024) >> 32));
    wr(REG_TDLEN, TX_COUNT * sizeof(struct tx_desc));
    wr(REG_TDH, 0);
    wr(REG_TDT, 0);
    wr(REG_TCTL, TCTL_EN | TCTL_PSP | (0x0F << 4) | (0x40 << 12));
    wr(REG_TIPG, 0x0060200A);

    // Bağlantının kurulmasını kısa süre bekle
    for (uint64_t end = timer_ticks() + 500; timer_ticks() < end && !(rd(REG_STATUS) & STATUS_LU); ) task_sleep_ms(10);
    net_cfg.up = rd(REG_STATUS) & STATUS_LU;
    ops->send = e1000_send;
    ops->poll = e1000_poll;
    ops->link_up = e1000_link;
    return true;
}

static bool e1000_send(const void *frame, size_t len) {
    if (!regs || len > BUF_SIZE || len < 14) return false;
    rmutex_lock(&tx_mutex);
    struct tx_desc *dsc = &tx[tx_cur];
    // Bu yuva hâlâ gönderilmediyse kısa süre bekle
    for (uint64_t end = timer_ticks() + 100; !(dsc->status & DESC_DD); ) {
        if (timer_ticks() > end) { rmutex_unlock(&tx_mutex); return false; }
        task_yield();
    }
    uint8_t *b = tx_buf[tx_cur];
    for (size_t i = 0; i < len; i++) b[i] = ((const uint8_t *)frame)[i];
    size_t padded = len < 60 ? 60 : len;              // Ethernet en kısa çerçeve
    for (size_t i = len; i < padded; i++) b[i] = 0;
    dsc->length = (uint16_t)padded;
    dsc->cmd = TX_EOP | TX_IFCS | TX_RS;
    dsc->status = 0;
    tx_cur = (tx_cur + 1) % TX_COUNT;
    wr(REG_TDT, tx_cur);
    net_cfg.tx_packets++;
    net_cfg.tx_bytes += padded;
    rmutex_unlock(&tx_mutex);
    return true;
}

static int e1000_poll(frame_handler_t handler) {
    if (!regs) return 0;
    int n = 0;
    while (rx[rx_cur].status & DESC_DD) {
        struct rx_desc *dsc = &rx[rx_cur];
        if (dsc->errors == 0 && dsc->length >= 14) {
            net_cfg.rx_packets++;
            net_cfg.rx_bytes += dsc->length;
            handler(rx_buf[rx_cur], dsc->length);
        } else {
            net_cfg.rx_dropped++;
        }
        dsc->status = 0;
        wr(REG_RDT, rx_cur);              // bu yuvayı karta geri ver
        rx_cur = (rx_cur + 1) % RX_COUNT;
        n++;
    }
    return n;
}
