#pragma once
#include <stdint.h>
#include <stdbool.h>

#define SECTOR_SIZE 512

struct disk_info {
    bool present;
    uint64_t sectors;       // toplam sektör (512 bayt)
    char model[41];
    int port;
};

// PCI'da AHCI denetleyicisi arar, ilk SATA diski hazırlar. Disk yoksa false.
bool ahci_init(void);
const struct disk_info *disk_get(void);

// Sektör okuma/yazma (tek görevli: içeride mutex var). Başarılıysa true.
bool disk_read(uint64_t lba, uint32_t count, void *buf);
bool disk_write(uint64_t lba, uint32_t count, const void *buf);
