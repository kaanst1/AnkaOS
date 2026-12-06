// Zamanlanmış görevler (zamanla servisi ve Ayarlar ortak kullanır)
//
// Görev dosyası /sistem/zamanla.txt: satır başına "zaman komut"; '#' yorum.
// "#- zaman komut" kapatılmış görevdir: listede görünür, servis çalıştırmaz.
#pragma once
#include "anka.h"

#define ZG_DOSYA   "/sistem/zamanla.txt"
#define ZG_GUNLUK  "/sistem/zamanla.log"
#define ZG_MAX     32
#define ZG_SATIR   256

enum { ZG_CRON, ZG_HER, ZG_ACILIS };

struct zgorev {
    int kind;
    bool kapali;
    uint64_t min, hour, dom, mon, dow;          // izinli değerler (bit maskesi)
    bool dom_star, dow_star;
    uint64_t period_ms, next_ms;                // ZG_HER (next_ms servis için)
    char line[ZG_SATIR];                        // "zaman komut" ("#- " öneki olmadan)
    uint16_t cmd_off;                           // line içinde komutun başı (kopyalanınca da geçerli)
};

extern char zg_hata[96];                        // son ayrıştırma/kaydetme hatası

static inline const char *zg_komut(const struct zgorev *o) { return o->line + o->cmd_off; }

bool zg_ayristir(const char *line, struct zgorev *o, bool need_cmd);
bool zg_cron_eslesir(const struct zgorev *o, uint64_t secs);
uint64_t zg_cron_sonraki(const struct zgorev *o, uint64_t after);    // 5 yıl içinde yoksa 0

int64_t zg_gun_no(int y, unsigned m, unsigned d);   // 1970-01-01'den gün sayısı
uint64_t zg_simdi(void);                             // yerel saat, saniye
void zg_tarih(uint64_t secs, char *b, size_t n);     // "06.12.2026 Ct 14:05"
// "sonraki: ...", "her 5 dakikada", "her açılışta" (kapalıysa "kapalı")
void zg_tarif(const struct zgorev *o, uint64_t now, char *b, size_t n);

int zg_yukle(struct zgorev *g, int max);              // kapalılar dahil; görev sayısı
bool zg_kaydet(const struct zgorev *g, int n);
long zg_servis_pid(void);                             // çalışan servis (bu süreç hariç), yoksa 0
