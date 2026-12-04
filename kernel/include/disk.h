#pragma once
#include <stdint.h>
#include <stdbool.h>

// Blok aygıt katmanı: AHCI (SATA) ve NVMe diskleri tek bir listede toplar.
// Üst katmanlar (kalıcılık, FAT32) her zaman 512 baytlık sektörlerle konuşur;
// sürücü gerekirse kendi blok boyuna (ör. 4096) çevirir.
#define SECTOR_SIZE 512
#define MAX_DISKS 8

struct disk_info {
    bool present;
    uint64_t sectors;       // toplam sektör (512 bayt)
    char model[41];
    int port;               // AHCI portu / NVMe ad alanı (namespace) numarası
    const char *bus;        // "SATA", "NVMe"
};

// Sürücünün aktarım fonksiyonu: ctx kayıtta verilen değer
typedef bool (*disk_rw_fn)(int ctx, uint64_t lba, uint32_t count, void *buf, bool write);
void disk_register(const struct disk_info *info, disk_rw_fn rw, int ctx);

// Disk 0 kalıcı dosya sistemi, disk 1 (varsa) FAT32 adayı
const struct disk_info *disk_get(void);
bool disk_read(uint64_t lba, uint32_t count, void *buf);
bool disk_write(uint64_t lba, uint32_t count, const void *buf);

int disk_total(void);
const struct disk_info *disk_get_n(int n);
bool disk_read_n(int n, uint64_t lba, uint32_t count, void *buf);
bool disk_write_n(int n, uint64_t lba, uint32_t count, const void *buf);
