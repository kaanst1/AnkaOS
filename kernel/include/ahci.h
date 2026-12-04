#pragma once
#include <stdint.h>
#include <stdbool.h>

#define SECTOR_SIZE 512
#define MAX_DISKS 4

struct disk_info {
    bool present;
    uint64_t sectors;       // toplam sektör (512 bayt)
    char model[41];
    int port;
};

// PCI'da AHCI denetleyicisi arar, bağlı SATA diskleri (en fazla MAX_DISKS) hazırlar. Disk yoksa false.
bool ahci_init(void);
const struct disk_info *disk_get(void);

// Sektör okuma/yazma (tek görevli: içeride mutex var). Başarılıysa true.
bool disk_read(uint64_t lba, uint32_t count, void *buf);
bool disk_write(uint64_t lba, uint32_t count, const void *buf);

// Birden fazla disk: n = 0, 1, ... (disk_read/write = disk 0)
int disk_total(void);
const struct disk_info *disk_get_n(int n);
bool disk_read_n(int n, uint64_t lba, uint32_t count, void *buf);
bool disk_write_n(int n, uint64_t lba, uint32_t count, const void *buf);
void ahci_debug(void (*out)(const char *line));   // ham denetleyici/port durumu
