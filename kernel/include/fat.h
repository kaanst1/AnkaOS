#pragma once
#include <stdint.h>
#include <stdbool.h>

// FAT32: ikinci diski path'e (ör. "/fat") bağlar. Yüklenen dosya sayısı; -2 FAT32 değil, -1 hata
int fat_mount(int disk, const char *path);
int fat_sync(void);          // değişiklikleri birime yaz (0 tamam, -2 sığmıyor, -1 disk hatası, -3 salt okunur)
bool fat_dirty(void);

struct fat_info {
    bool mounted, dirty, read_only;
    int disk;
    char label[12];
    uint32_t cluster_bytes, clusters;
    uint64_t used_clusters, syncs;
};
void fat_get_info(struct fat_info *out);
