// Blok aygıt katmanı: sürücüler (ahci.c, nvme.c) disklerini buraya kaydeder.
#include "disk.h"

static struct {
    struct disk_info info;
    disk_rw_fn rw;
    int ctx;
} disks[MAX_DISKS];
static int count;
static struct disk_info no_disk;

void disk_register(const struct disk_info *info, disk_rw_fn rw, int ctx) {
    if (count >= MAX_DISKS) return;
    disks[count].info = *info;
    disks[count].rw = rw;
    disks[count].ctx = ctx;
    count++;
}

int disk_total(void) { return count; }
const struct disk_info *disk_get_n(int n) { return n >= 0 && n < count ? &disks[n].info : &no_disk; }
const struct disk_info *disk_get(void) { return disk_get_n(0); }

static bool transfer(int n, uint64_t lba, uint32_t c, void *buf, bool write) {
    if (n < 0 || n >= count || lba + c > disks[n].info.sectors || lba + c < lba) return false;
    return disks[n].rw(disks[n].ctx, lba, c, buf, write);
}

bool disk_read_n(int n, uint64_t lba, uint32_t c, void *buf) { return transfer(n, lba, c, buf, false); }
bool disk_write_n(int n, uint64_t lba, uint32_t c, const void *buf) { return transfer(n, lba, c, (void *)buf, true); }
bool disk_read(uint64_t lba, uint32_t c, void *buf) { return transfer(0, lba, c, buf, false); }
bool disk_write(uint64_t lba, uint32_t c, const void *buf) { return transfer(0, lba, c, (void *)buf, true); }
