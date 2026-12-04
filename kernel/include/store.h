#pragma once
#include <stdint.h>
#include <stdbool.h>

// Kalıcılık: RAM dosya sisteminin anlık görüntüsünü (ustar arşivi) diske yazar/okur.
//
// Disk düzeni:
//   sektör 0          süper blok (imza, iki yuvanın nesil/boyut/CRC bilgisi, aktif yuva)
//   sektör 64...      yuva 0  |  yuva 1   (diskin kalanı ikiye bölünür)
// Yeni görüntü her zaman aktif OLMAYAN yuvaya yazılır, sonra süper blok tek sektörlük bir
// yazmayla güncellenir: yazma yarıda kesilse bile önceki sağlam görüntü kalır.

// STORE_FOREIGN: disk ne AnkaOS diski ne de boş (gerçek bilgisayarın diski olabilir) -> dokunulmaz
enum store_load_result { STORE_LOADED, STORE_EMPTY, STORE_CORRUPT, STORE_NO_DISK, STORE_FOREIGN };

enum store_load_result store_load(int *files_out);   // diskten yükle (başarılıysa dosya sistemi değişir)
bool store_sync(void);                               // şimdi yaz (değişiklik yoksa da)
bool store_wipe(void);                               // süper bloğu sil: sonraki açılış initrd'den
void store_task(void *arg);                          // arka plan: değişiklik varsa 2 sn'de bir yaz

struct store_info {
    bool disk;
    uint64_t generation;        // diske yazılmış son görüntünün nesli
    uint64_t bytes;             // son görüntünün boyutu
    int slot;
    uint64_t slot_bytes;        // bir yuvanın kapasitesi
    uint64_t syncs;             // bu açılışta kaç kez yazıldı
    bool dirty;                 // kaydedilmemiş değişiklik var mı
};
void store_get_info(struct store_info *out);
