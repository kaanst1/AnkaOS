// Realtek RTL8139 ağ kartı (10/100). Eski ama basit; QEMU'da "-nic user,model=rtl8139" ile denenir.
//
// Alma: kart gelen çerçeveleri 8 KiB'lık dairesel tampona art arda yazar (her birinin başında
// 4 baytlık başlık: durum + uzunluk). WRAP açık: tampon sonunda bölünmez, taşan kısım tamponun
// ötesine yazılır (bu yüzden 8 KiB + 16 + 1500 bayt bitişik bellek). CAPR ile okunan yeri bildiririz.
// Gönderme: 4 gönderme yuvası (TSAD0-3 adres, TSD0-3 durum/uzunluk); sırayla kullanılır.
#include <stddef.h>
#include "net.h"
#include "pci.h"
#include "mm.h"
#include "io.h"
#include "sched.h"
#include "timer.h"
#include "format.h"

#define R_IDR0   0x00
#define R_TSD0   0x10
#define R_TSAD0  0x20
#define R_RBSTART 0x30
#define R_CR     0x37
#define R_CAPR   0x38
#define R_CBR    0x3A
#define R_IMR    0x3C
#define R_ISR    0x3E
#define R_TCR    0x40
#define R_RCR    0x44
#define R_CONFIG1 0x52
#define R_MSR    0x58

#define CR_BUFE  0x01
#define CR_TE    0x04
#define CR_RE    0x08
#define CR_RST   0x10
#define TSD_OWN  (1u << 13)
#define TSD_TOK  (1u << 15)

#define RX_LEN   8192
#define RX_ALLOC (RX_LEN + 16 + 1536)

static uint16_t io;
static uint8_t *rx_buf;
static uint32_t rx_off;
static uint8_t *tx_buf[4];
static uint64_t tx_phys[4];
static int tx_cur;
static struct rmutex tx_mutex;

static bool send(const void *frame, size_t len) {
    if (len > 1514 || len < 14) return false;
    rmutex_lock(&tx_mutex);
    uint16_t tsd = (uint16_t)(R_TSD0 + tx_cur * 4);
    // Yuva önceki gönderimi bitirmiş olmalı (OWN: kart tamponu bıraktı). Kurulumdan sonra ilk kez 1.
    for (uint64_t end = timer_ticks() + 100; !(inl(io + tsd) & TSD_OWN); ) {
        if (timer_ticks() > end) { rmutex_unlock(&tx_mutex); return false; }
        task_yield();
    }
    uint8_t *b = tx_buf[tx_cur];
    for (size_t i = 0; i < len; i++) b[i] = ((const uint8_t *)frame)[i];
    size_t padded = len < 60 ? 60 : len;
    for (size_t i = len; i < padded; i++) b[i] = 0;
    outl(io + R_TSAD0 + tx_cur * 4, (uint32_t)tx_phys[tx_cur]);
    outl(io + tsd, (uint32_t)padded);                 // OWN=0: gönder
    tx_cur = (tx_cur + 1) % 4;
    net_cfg.tx_packets++;
    net_cfg.tx_bytes += padded;
    rmutex_unlock(&tx_mutex);
    return true;
}

static int poll(frame_handler_t handler) {
    int n = 0;
    while (!(inb(io + R_CR) & CR_BUFE) && n < 64) {
        uint8_t *p = rx_buf + rx_off;
        uint16_t status = (uint16_t)(p[0] | p[1] << 8);
        uint16_t len = (uint16_t)(p[2] | p[3] << 8);   // CRC dahil
        if (!(status & 1) || len < 18 || len > 1518) {  // bozuk: kartı sıfırlamak yerine baştan al
            net_cfg.rx_dropped++;
            rx_off = 0;
            outb(io + R_CR, CR_RE | CR_TE);
            outw(io + R_CAPR, (uint16_t)(inw(io + R_CBR) - 0x10));
            break;
        }
        net_cfg.rx_packets++;
        net_cfg.rx_bytes += len - 4u;
        handler(p + 4, len - 4u);
        rx_off = (rx_off + len + 4 + 3) & ~3u;
        rx_off %= RX_LEN;
        outw(io + R_CAPR, (uint16_t)(rx_off - 0x10));
        n++;
    }
    outw(io + R_ISR, 0xFFFF);                          // durum bitlerini temizle (taşma vb.)
    return n;
}

static bool link_up(void) { return !(inb(io + R_MSR) & 0x04); }   // MSR.LINKB: 1 = bağlantı yok

bool rtl8139_init(struct nic_ops *ops) {
    const struct pci_device *d = NULL;
    for (int i = 0; i < pci_count() && !d; i++) {
        const struct pci_device *p = pci_get(i);
        if (p->vendor == 0x10EC && p->device == 0x8139) d = p;
    }
    if (!d) return false;
    uint32_t bar0 = pci_read32(d, 0x10);
    if (!(bar0 & 1)) return false;                     // I/O BAR bekleniyor
    io = (uint16_t)(bar0 & ~3u);
    pci_enable_bus_master(d);
    pci_write32(d, 0x04, pci_read32(d, 0x04) | 1);     // I/O erişimini de aç

    outb(io + R_CONFIG1, 0);                           // uyandır
    outb(io + R_CR, CR_RST);
    for (uint64_t end = timer_ticks() + 100; (inb(io + R_CR) & CR_RST) && timer_ticks() < end; ) task_yield();
    if (inb(io + R_CR) & CR_RST) return false;

    uint64_t rxp = pmm_alloc_contig((RX_ALLOC + PAGE_SIZE - 1) / PAGE_SIZE);
    if (!rxp) return false;
    rx_buf = phys_to_virt(rxp);
    for (int i = 0; i < 4; i += 2) {                    // iki gönderme tamponu bir sayfada
        uint64_t p = pmm_alloc();
        if (!p) return false;
        tx_phys[i] = p; tx_buf[i] = phys_to_virt(p);
        tx_phys[i + 1] = p + 2048; tx_buf[i + 1] = tx_buf[i] + 2048;
    }
    for (int i = 0; i < 6; i++) net_cfg.mac[i] = inb(io + R_IDR0 + i);

    outl(io + R_RBSTART, (uint32_t)rxp);
    outw(io + R_IMR, 0);                               // kesme yok: net görevi yoklar
    outb(io + R_CR, CR_RE | CR_TE);
    outl(io + R_RCR, 0x0F | (1u << 7));                // tüm/fiziksel/çoklu/yayın kabul, WRAP, 8 KiB
    outl(io + R_TCR, 0x03000600);                      // standart çerçeve arası boşluk, 1024 bayt DMA
    outw(io + R_CAPR, (uint16_t)(0 - 0x10));
    rx_off = 0;
    tx_cur = 0;

    ksnprintf(net_cfg.nic_name, sizeof net_cfg.nic_name, "Realtek RTL8139");
    for (uint64_t end = timer_ticks() + 500; timer_ticks() < end && !link_up(); ) task_sleep_ms(10);
    net_cfg.up = link_up();
    ops->send = send;
    ops->poll = poll;
    ops->link_up = link_up;
    return true;
}
