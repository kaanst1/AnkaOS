// AHCI (SATA) disk sürücüsü.
//
// Denetleyicinin register'ları PCI BAR5'te (ABAR). Her SATA portunun bir komut listesi
// (32 komut yuvası), bir alınan-FIS alanı ve komut tabloları vardır. Bir okuma/yazma için:
//   1) komut tablosuna ATA komutunu (FIS) ve veri tamponlarının fiziksel adreslerini (PRDT) yaz,
//   2) komut başlığını doldur, 3) port'un CI register'ında yuvayı işaretle,
//   4) denetleyici veriyi DMA ile aktarıp bitini temizleyene kadar bekle.
// Kesme kullanmıyoruz: bekleme sırasında CPU diğer görevlere bırakılıyor.
#include <stddef.h>
#include "ahci.h"
#include "pci.h"
#include "mm.h"
#include "sched.h"
#include "timer.h"
#include "kprintf.h"

// HBA genel register'ları
#define HBA_CAP  0x00
#define HBA_GHC  0x04
#define HBA_PI   0x0C
#define GHC_AE   (1u << 31)

// Port register'ları (0x100 + port * 0x80)
#define PX_CLB   0x00
#define PX_CLBU  0x04
#define PX_FB    0x08
#define PX_FBU   0x0C
#define PX_IS    0x10
#define PX_IE    0x14
#define PX_CMD   0x18
#define PX_TFD   0x20
#define PX_SIG   0x24
#define PX_SSTS  0x28
#define PX_SCTL  0x2C
#define PX_SERR  0x30
#define PX_CI    0x38

#define CMD_ST   (1u << 0)
#define CMD_SUD  (1u << 1)        // diski döndür (staggered spin-up)
#define CMD_POD  (1u << 2)        // cihaza güç ver
#define CMD_FRE  (1u << 4)
#define CMD_FR   (1u << 14)
#define CMD_CR   (1u << 15)
#define TFD_BSY  0x80
#define TFD_DRQ  0x08
#define TFD_ERR  0x01
#define IS_TFES  (1u << 30)

#define SIG_SATA 0x00000101

#define ATA_IDENTIFY       0xEC
#define ATA_READ_DMA_EXT   0x25
#define ATA_WRITE_DMA_EXT  0x35

// Bir komutta en fazla 16 sayfa (64 KiB = 128 sektör) aktarılır; her sayfa ayrı PRDT girişi
#define DMA_PAGES 16
#define MAX_SECTORS_PER_CMD (DMA_PAGES * 8)

struct cmd_header {
    uint16_t flags;         // bit 0-4: FIS uzunluğu (dword), bit 6: yazma
    uint16_t prdtl;         // PRDT giriş sayısı
    volatile uint32_t prdbc;
    uint32_t ctba, ctbau;   // komut tablosunun fiziksel adresi
    uint32_t reserved[4];
} __attribute__((packed));

struct prdt_entry {
    uint32_t dba, dbau;     // veri tamponu fiziksel adresi
    uint32_t reserved;
    uint32_t dbc;           // bayt sayısı - 1
} __attribute__((packed));

struct cmd_table {
    uint8_t cfis[64];       // komut FIS'i
    uint8_t acmd[16];
    uint8_t reserved[48];
    struct prdt_entry prdt[DMA_PAGES];
} __attribute__((packed));

struct ahci_disk {
    volatile uint8_t *regs;              // port register'ları
    struct cmd_header *cmd_list;         // komut listesi (sadece yuva 0 kullanılıyor)
    struct cmd_table *cmd_table;
    uint64_t dma_phys[DMA_PAGES];
    struct disk_info info;
};

static volatile uint8_t *abar;
#define AHCI_MAX_DISKS 4
static struct ahci_disk disks[AHCI_MAX_DISKS];
static int disk_count;
static struct ahci_disk *cur;            // setup/run_command'ın çalıştığı disk
static struct rmutex ahci_mutex;         // tüm aktarımlar tek kilit altında (cur ortak)

static inline uint32_t hba_read(uint32_t off) { return *(volatile uint32_t *)(abar + off); }
static inline void hba_write(uint32_t off, uint32_t v) { *(volatile uint32_t *)(abar + off) = v; }
static inline uint32_t port_read(uint32_t off) { return *(volatile uint32_t *)(cur->regs + off); }
static inline void port_write(uint32_t off, uint32_t v) { *(volatile uint32_t *)(cur->regs + off) = v; }

// Koşul sağlanana kadar bekle (CPU'yu diğer görevlere bırakarak); zaman aşımında false
static bool wait_until(uint32_t off, uint32_t mask, bool set, uint64_t timeout_ms) {
    uint64_t end = timer_ticks() + timeout_ms * TIMER_HZ / 1000 + 1;
    while (((port_read(off) & mask) != 0) != set) {
        if (timer_ticks() > end) return false;
        if (sched_active()) task_yield();
    }
    return true;
}

static bool port_stop(void) {
    port_write(PX_CMD, port_read(PX_CMD) & ~CMD_ST);
    if (!wait_until(PX_CMD, CMD_CR, false, 500)) return false;
    port_write(PX_CMD, port_read(PX_CMD) & ~CMD_FRE);
    return wait_until(PX_CMD, CMD_FR, false, 500);
}

static void port_start(void) {
    wait_until(PX_CMD, CMD_CR, false, 500);
    port_write(PX_CMD, port_read(PX_CMD) | CMD_FRE);
    port_write(PX_CMD, port_read(PX_CMD) | CMD_ST);
}

// Tek komut çalıştır. Veri DMA sayfalarında (dma_phys) aktarılır.
static bool run_command(uint8_t command, uint64_t lba, uint32_t sectors, bool write) {
    uint32_t bytes = sectors * SECTOR_SIZE;
    uint32_t pages = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;

    if (!wait_until(PX_TFD, TFD_BSY | TFD_DRQ, false, 1000)) return false;

    struct cmd_table *t = cur->cmd_table;
    for (size_t i = 0; i < sizeof t->cfis; i++) t->cfis[i] = 0;
    t->cfis[0] = 0x27;                  // FIS türü: Host -> Cihaz register FIS
    t->cfis[1] = 0x80;                  // "komut" biti
    t->cfis[2] = command;
    t->cfis[4] = (uint8_t)lba;
    t->cfis[5] = (uint8_t)(lba >> 8);
    t->cfis[6] = (uint8_t)(lba >> 16);
    t->cfis[7] = 1 << 6;                // LBA modu
    t->cfis[8] = (uint8_t)(lba >> 24);
    t->cfis[9] = (uint8_t)(lba >> 32);
    t->cfis[10] = (uint8_t)(lba >> 40);
    t->cfis[12] = (uint8_t)sectors;
    t->cfis[13] = (uint8_t)(sectors >> 8);

    for (uint32_t i = 0; i < pages; i++) {
        uint32_t chunk = bytes - i * PAGE_SIZE < PAGE_SIZE ? bytes - i * PAGE_SIZE : PAGE_SIZE;
        t->prdt[i] = (struct prdt_entry){
            .dba = (uint32_t)cur->dma_phys[i], .dbau = (uint32_t)(cur->dma_phys[i] >> 32), .dbc = chunk - 1,
        };
    }

    struct cmd_header *h = &cur->cmd_list[0];
    h->flags = (uint16_t)(5 | (write ? 1 << 6 : 0));   // FIS 5 dword
    h->prdtl = (uint16_t)pages;
    h->prdbc = 0;

    port_write(PX_IS, 0xFFFFFFFF);       // eski durum bitlerini temizle
    port_write(PX_CI, 1);                // yuva 0: çalıştır
    for (uint64_t end = timer_ticks() + 5 * TIMER_HZ; ; ) {
        if (!(port_read(PX_CI) & 1)) break;
        if (port_read(PX_IS) & IS_TFES) return false;    // cihaz hata bildirdi
        if (timer_ticks() > end) return false;
        if (sched_active()) task_yield();
    }
    return !(port_read(PX_IS) & IS_TFES) && !(port_read(PX_TFD) & TFD_ERR);
}

static bool setup_port(int p) {
    cur = &disks[disk_count];
    cur->regs = abar + 0x100 + p * 0x80;
    if (!port_stop()) return false;

    // Komut listesi (1 KiB), alınan FIS (256 B) ve komut tablosu aynı sayfada
    uint64_t page = pmm_alloc();
    if (!page) return false;
    uint8_t *v = phys_to_virt(page);
    for (int i = 0; i < (int)PAGE_SIZE; i++) v[i] = 0;
    cur->cmd_list = (struct cmd_header *)v;
    cur->cmd_table = (struct cmd_table *)(v + 0x500);  // 128 bayt hizalı olmalı
    port_write(PX_CLB, (uint32_t)page);
    port_write(PX_CLBU, (uint32_t)(page >> 32));
    port_write(PX_FB, (uint32_t)(page + 0x400));
    port_write(PX_FBU, (uint32_t)((page + 0x400) >> 32));
    uint64_t ct = page + 0x500;
    cur->cmd_list[0].ctba = (uint32_t)ct;
    cur->cmd_list[0].ctbau = (uint32_t)(ct >> 32);

    for (int i = 0; i < DMA_PAGES; i++) {
        cur->dma_phys[i] = pmm_alloc();
        if (!cur->dma_phys[i]) return false;
    }

    port_write(PX_SERR, 0xFFFFFFFF);
    port_write(PX_IS, 0xFFFFFFFF);
    port_write(PX_IE, 0);                // kesme yok, sorgulama ile çalışıyoruz

    // İmza, diskin ilk durum bildirimi (D2H FIS) ile gelir ve sadece FIS alımı açıkken kaydedilir.
    // Firmware portu hiç kullanmadıysa (ör. UEFI USB'den açılış) FRE'yi açıp COMRESET ile yeniden iste.
    port_write(PX_CMD, port_read(PX_CMD) | CMD_FRE);
    if (port_read(PX_SIG) == 0xFFFFFFFF) {
        port_write(PX_SCTL, (port_read(PX_SCTL) & ~0xFu) | 1);
        for (uint64_t end = timer_ticks() + 2; timer_ticks() < end; ) task_yield();
        port_write(PX_SCTL, port_read(PX_SCTL) & ~0xFu);
        for (uint64_t end = timer_ticks() + 500 * TIMER_HZ / 1000;
             timer_ticks() < end && port_read(PX_SIG) == 0xFFFFFFFF; ) task_yield();
        port_write(PX_SERR, 0xFFFFFFFF);
    }
    if (port_read(PX_SIG) != SIG_SATA) { port_stop(); return false; }   // CD-ROM vb.: disk değil
    port_start();

    // IDENTIFY: boyut ve model
    if (!run_command(ATA_IDENTIFY, 0, 1, false)) return false;
    uint16_t *id = phys_to_virt(cur->dma_phys[0]);
    struct disk_info info = { 0 };
    info.sectors = (uint64_t)id[100] | (uint64_t)id[101] << 16 | (uint64_t)id[102] << 32 | (uint64_t)id[103] << 48;
    if (info.sectors == 0) info.sectors = (uint64_t)id[60] | (uint64_t)id[61] << 16;  // LBA28
    for (int i = 0; i < 20; i++) {       // model adı: kelime başına baytlar ters
        info.model[i * 2] = (char)(id[27 + i] >> 8);
        info.model[i * 2 + 1] = (char)(id[27 + i] & 0xFF);
    }
    int n = 40;
    while (n > 0 && info.model[n - 1] == ' ') n--;
    info.model[n] = '\0';
    info.port = p;
    info.present = true;
    info.bus = "SATA";
    cur->info = info;
    disk_count++;
    return true;
}

static bool ahci_rw(int dn, uint64_t lba, uint32_t count, void *buf, bool write);

int ahci_init(void) {
    const struct pci_device *d = pci_find_class(0x01, 0x06, 0x01);
    if (!d) return 0;
    pci_enable_bus_master(d);
    uint64_t bar5 = pci_read32(d, 0x24) & ~0xFULL;
    abar = vmm_map_mmio(bar5, 0x1100);
    if (!abar) return 0;
    hba_write(HBA_GHC, hba_read(HBA_GHC) | GHC_AE);   // AHCI modunu aç

    uint32_t pi = hba_read(HBA_PI);
    // Firmware portları hiç başlatmamış olabilir (ör. UEFI USB'den açılınca): döndür, güç ver ve
    // bağlantı kurulmamışsa COMRESET ile yeniden kur. Tüm portlar aynı anda sıfırlanır ve birlikte
    // beklenir (sırayla port başına 300 ms, boş 6 portlu bir denetleyicide açılışı 1.5 sn uzatıyordu).
    // Port: bağlantı (DET=3) kurulunca hazır; 100 ms boyunca hiç cihaz görülmezse (DET=0) boş sayılır
    // (Linux libata'nın "debounce" süresi); en fazla 300 ms.
    uint32_t pending = 0;
    for (int p = 0; p < 32; p++) {
        if (!(pi & (1u << p))) continue;
        volatile uint8_t *pr = abar + 0x100 + p * 0x80;
        *(volatile uint32_t *)(pr + PX_CMD) |= CMD_SUD | CMD_POD;
        volatile uint32_t *sctl = (volatile uint32_t *)(pr + PX_SCTL);
        if ((*(volatile uint32_t *)(pr + PX_SSTS) & 0xF) != 3) {
            *sctl = (*sctl & ~0xFu) | 1;                         // COMRESET başlat
            pending |= 1u << p;
        }
    }
    if (pending) {
        for (uint64_t end = timer_ticks() + 2; timer_ticks() < end; ) task_yield();
        for (int p = 0; p < 32; p++)
            if (pending & (1u << p)) {
                volatile uint32_t *sctl = (volatile uint32_t *)(abar + 0x100 + p * 0x80 + PX_SCTL);
                *sctl &= ~0xFu;                                   // bırak
            }
        uint64_t start = timer_ticks(), seen[32];
        for (int p = 0; p < 32; p++) seen[p] = start;
        while (pending && timer_ticks() < start + 300 * TIMER_HZ / 1000) {
            uint64_t now = timer_ticks();
            for (int p = 0; p < 32; p++) {
                if (!(pending & (1u << p))) continue;
                uint32_t det = *(volatile uint32_t *)(abar + 0x100 + p * 0x80 + PX_SSTS) & 0xF;
                if (det == 3) pending &= ~(1u << p);
                else if (det) seen[p] = now;                      // cihaz var, bağlantı kuruluyor
                else if (now - seen[p] >= 100 * TIMER_HZ / 1000) pending &= ~(1u << p);
            }
            task_yield();
        }
    }
    for (int p = 0; p < 32; p++) {
        if (!(pi & (1u << p))) continue;
        volatile uint8_t *pr = abar + 0x100 + p * 0x80;
        volatile uint32_t *ssts_r = (volatile uint32_t *)(pr + PX_SSTS);
        uint32_t ssts = *ssts_r;
        uint32_t sig = *(volatile uint32_t *)(pr + PX_SIG);
        // İmza, cihazın ilk durum bildiriminden sonra gelir: kısa süre bekle
        for (uint64_t end = timer_ticks() + 300 * TIMER_HZ / 1000;
             (ssts & 0xF) == 3 && sig == 0xFFFFFFFF && timer_ticks() < end; sig = *(volatile uint32_t *)(pr + PX_SIG))
            task_yield();
        // DET=3: cihaz bağlı ve iletişim kurulmuş. İmza henüz yoksa (FIS alımı kapalıydı) setup_port
        // FRE'yi açıp yeniden ister; CD-ROM gibi SATA disk olmayanları orada atlar.
        if ((ssts & 0xF) == 3 && (sig == SIG_SATA || sig == 0xFFFFFFFF) && disk_count < AHCI_MAX_DISKS) setup_port(p);
    }
    for (int i = 0; i < disk_count; i++) disk_register(&disks[i].info, ahci_rw, i);
    return disk_count;
}

static bool ahci_rw(int dn, uint64_t lba, uint32_t count, void *buf, bool write) {
    if (dn < 0 || dn >= disk_count || lba + count > disks[dn].info.sectors) return false;
    struct ahci_disk *d = &disks[dn];
    rmutex_lock(&ahci_mutex);
    cur = d;
    uint8_t *p = buf;
    bool ok = true;
    while (count > 0 && ok) {
        uint32_t n = count < MAX_SECTORS_PER_CMD ? count : MAX_SECTORS_PER_CMD;
        uint32_t bytes = n * SECTOR_SIZE;
        if (write)   // kullanıcı tamponundan DMA sayfalarına kopyala
            for (uint32_t i = 0; i < bytes; i++)
                ((uint8_t *)phys_to_virt(d->dma_phys[i / PAGE_SIZE]))[i % PAGE_SIZE] = p[i];
        ok = run_command(write ? ATA_WRITE_DMA_EXT : ATA_READ_DMA_EXT, lba, n, write);
        if (ok && !write)
            for (uint32_t i = 0; i < bytes; i++)
                p[i] = ((uint8_t *)phys_to_virt(d->dma_phys[i / PAGE_SIZE]))[i % PAGE_SIZE];
        lba += n;
        count -= n;
        p += bytes;
    }
    rmutex_unlock(&ahci_mutex);
    return ok;
}

// Tanı: disk bulunamazsa denetleyicinin ham durumu (gerçek donanımda sorun gidermek için)
void ahci_debug(void (*out)(const char *line)) {
    char buf[160];
    const struct pci_device *d = pci_find_class(0x01, 0x06, 0x01);
    if (!d) { out("AHCI denetleyici (PCI 01:06:01) yok"); return; }
    ksnprintf(buf, sizeof buf, "AHCI %02x:%02x.%u  BAR5=%x  komut=%x", d->bus, d->dev, d->func,
              pci_read32(d, 0x24), pci_read32(d, 0x04) & 0xFFFF);
    out(buf);
    if (!abar) { out("ABAR eşlenmemiş"); return; }
    ksnprintf(buf, sizeof buf, "CAP=%x GHC=%x PI=%x", hba_read(HBA_CAP), hba_read(HBA_GHC), hba_read(HBA_PI));
    out(buf);
    uint32_t pi = hba_read(HBA_PI);
    for (int p = 0; p < 32; p++) {
        if (!(pi & (1u << p))) continue;
        volatile uint8_t *pr = abar + 0x100 + p * 0x80;
        ksnprintf(buf, sizeof buf, "  port %d: SSTS=%x SIG=%x CMD=%x TFD=%x", p,
                  *(volatile uint32_t *)(pr + PX_SSTS), *(volatile uint32_t *)(pr + PX_SIG),
                  *(volatile uint32_t *)(pr + PX_CMD), *(volatile uint32_t *)(pr + PX_TFD));
        out(buf);
    }
}
