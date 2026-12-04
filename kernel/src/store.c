// Dosya sistemi anlık görüntülerini diske yazar/okur. Ayrıntılar store.h'de.
#include <stddef.h>
#include "store.h"
#include "ahci.h"
#include "vfs.h"
#include "mm.h"
#include "sched.h"
#include "kprintf.h"
#include "fat.h"

#define SB_MAGIC     "ANKAFS01"
#define SLOT_START   64          // ilk yuvanın başladığı sektör
#define SYNC_PERIOD_MS 2000

struct slot_desc {
    uint64_t generation;        // 0 = boş yuva
    uint64_t bytes;
    uint32_t crc;
    uint32_t reserved;
} __attribute__((packed));

struct superblock {
    char magic[8];
    uint32_t version;
    uint32_t active;            // geçerli görüntünün yuvası (0/1)
    struct slot_desc slot[2];
    uint8_t pad[SECTOR_SIZE - 8 - 4 - 4 - 2 * 24 - 4];
    uint32_t crc;               // bu bloğun (crc alanı hariç) CRC32'si
} __attribute__((packed));

_Static_assert(sizeof(struct superblock) == SECTOR_SIZE, "süper blok bir sektör olmalı");

static struct superblock sb;
static bool sb_valid;
static uint64_t saved_generation;   // diske yazılmış vfs_generation değeri
static uint64_t sync_count;
static struct rmutex store_mutex;

// ---- CRC32 (IEEE) --------------------------------------------------------------

static uint32_t crc_table[256];

static uint32_t crc32(const void *data, uint64_t len) {
    if (!crc_table[1]) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crc_table[i] = c;
        }
    }
    uint32_t c = 0xFFFFFFFFu;
    const uint8_t *p = data;
    for (uint64_t i = 0; i < len; i++) c = crc_table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

// ---- disk düzeni ---------------------------------------------------------------

static uint64_t slot_sectors(void) {
    const struct disk_info *d = disk_get();
    return d->sectors > SLOT_START ? (d->sectors - SLOT_START) / 2 : 0;
}

static uint64_t slot_lba(int slot) { return SLOT_START + (uint64_t)slot * slot_sectors(); }

static bool sb_ok(const struct superblock *s) {
    for (int i = 0; i < 8; i++) if (s->magic[i] != SB_MAGIC[i]) return false;
    return s->crc == crc32(s, offsetof(struct superblock, crc)) && s->active < 2;
}

static bool write_sb(void) {
    sb.crc = crc32(&sb, offsetof(struct superblock, crc));
    return disk_write(0, 1, &sb);
}

// Bir yuvadaki görüntüyü okuyup doğrular; geçerliyse heap tamponu döner
static uint8_t *read_slot(int slot) {
    struct slot_desc *d = &sb.slot[slot];
    if (!d->generation || !d->bytes || d->bytes > slot_sectors() * SECTOR_SIZE) return NULL;
    uint32_t sectors = (uint32_t)((d->bytes + SECTOR_SIZE - 1) / SECTOR_SIZE);
    uint8_t *buf = kmalloc((uint64_t)sectors * SECTOR_SIZE);
    if (!buf) return NULL;
    if (!disk_read(slot_lba(slot), sectors, buf) || crc32(buf, d->bytes) != d->crc) {
        kfree(buf);
        return NULL;
    }
    return buf;
}

// ---- genel API -----------------------------------------------------------------

// İlk 64 sektör (süper blok + yuva başlangıcı öncesi; MBR/GPT de burada) tamamen sıfır mı?
static bool disk_is_blank(void) {
    uint8_t *buf = kmalloc(64 * SECTOR_SIZE);
    if (!buf) return false;
    bool blank = disk_read(0, 64, buf);
    for (int i = 0; blank && i < 64 * SECTOR_SIZE; i++) if (buf[i]) blank = false;
    kfree(buf);
    return blank;
}

enum store_load_result store_load(int *files_out) {
    if (!disk_get()->present) return STORE_NO_DISK;
    rmutex_lock(&store_mutex);
    enum store_load_result r = STORE_EMPTY;
    if (disk_read(0, 1, &sb) && sb_ok(&sb)) {
        sb_valid = true;
        // Önce aktif yuva, bozuksa diğeri
        int order[2] = { (int)sb.active, 1 - (int)sb.active };
        r = STORE_CORRUPT;
        for (int i = 0; i < 2; i++) {
            uint8_t *buf = read_slot(order[i]);
            if (!buf) continue;
            vfs_clear();
            int n = vfs_load_tar(buf, sb.slot[order[i]].bytes);
            kfree(buf);
            if (n < 0) continue;
            if (i == 1) klog_warn("Disk: aktif görüntü bozuk, önceki görüntü kullanıldı");
            sb.active = (uint32_t)order[i];
            saved_generation = vfs_generation();
            *files_out = n;
            r = STORE_LOADED;
            break;
        }
    } else if (!disk_is_blank()) {
        // GÜVENLİK: AnkaOS diski değil ve boş da değil (bölüm tablosu, başka bir işletim sistemi,
        // kullanıcı verisi olabilir). Gerçek bir bilgisayarda o diski asla biçimlendirme.
        sb_valid = false;
        r = STORE_FOREIGN;
    } else {
        // Tamamen boş disk: boş süper blok hazırla (ilk sync biçimlendirir)
        for (size_t i = 0; i < sizeof sb; i++) ((uint8_t *)&sb)[i] = 0;
        for (int i = 0; i < 8; i++) sb.magic[i] = SB_MAGIC[i];
        sb.version = 1;
        sb_valid = true;
    }
    rmutex_unlock(&store_mutex);
    return r;
}

bool store_sync(void) {
    if (!disk_get()->present || !sb_valid) return false;
    rmutex_lock(&store_mutex);
    uint64_t gen = vfs_generation();
    uint8_t *tar;
    uint64_t size;
    bool ok = false;
    if (vfs_export_tar(&tar, &size) == VFS_OK) {
        if (size <= slot_sectors() * SECTOR_SIZE) {
            int target = sb.slot[sb.active].generation ? 1 - (int)sb.active : (int)sb.active;
            uint32_t sectors = (uint32_t)((size + SECTOR_SIZE - 1) / SECTOR_SIZE);
            // Son sektörün kalan kısmı sıfır olsun diye tamponu sektöre tamamla
            uint8_t *padded = krealloc(tar, (uint64_t)sectors * SECTOR_SIZE);
            if (padded) {
                tar = padded;
                for (uint64_t i = size; i < (uint64_t)sectors * SECTOR_SIZE; i++) tar[i] = 0;
                if (disk_write(slot_lba(target), sectors, tar)) {
                    uint64_t next_gen = sb.slot[0].generation > sb.slot[1].generation
                                      ? sb.slot[0].generation : sb.slot[1].generation;
                    sb.slot[target] = (struct slot_desc){ next_gen + 1, size, crc32(tar, size), 0 };
                    sb.active = (uint32_t)target;
                    ok = write_sb();             // işlem noktası: tek sektör
                }
            }
        } else {
            klog_err("Disk: dosya sistemi (%lu KiB) yuvaya sığmıyor", size >> 10);
        }
        kfree(tar);
    }
    if (ok) {
        saved_generation = gen;
        sync_count++;
    }
    rmutex_unlock(&store_mutex);
    return ok;
}

bool store_wipe(void) {
    if (!disk_get()->present) return false;
    rmutex_lock(&store_mutex);
    // GÜVENLİK: sadece gerçekten AnkaOS diskiyse sil (gerçek bir diskte sektör 0 bölüm tablosudur)
    struct superblock cur;
    if (!disk_read(0, 1, &cur) || !sb_ok(&cur)) { rmutex_unlock(&store_mutex); return false; }
    uint8_t zero[SECTOR_SIZE] = { 0 };
    bool ok = disk_write(0, 1, zero);
    sb_valid = false;                 // bu açılışta artık otomatik yazma yok
    rmutex_unlock(&store_mutex);
    return ok;
}

void store_task(void *arg) {
    (void)arg;
    for (;;) {
        task_sleep_ms(SYNC_PERIOD_MS);
        if (sb_valid && vfs_generation() != saved_generation) store_sync();
        if (fat_dirty()) fat_sync();
    }
}

void store_get_info(struct store_info *out) {
    *out = (struct store_info){
        .disk = disk_get()->present,
        .generation = sb.slot[sb.active].generation,
        .bytes = sb.slot[sb.active].bytes,
        .slot = (int)sb.active,
        .slot_bytes = disk_get()->present ? slot_sectors() * SECTOR_SIZE : 0,
        .syncs = sync_count,
        .dirty = sb_valid && vfs_generation() != saved_generation,
    };
}
