#pragma once
// Kalıcı sistem ayarları: /sistem/ayarlar.txt ("anahtar=değer" satırları). Değişiklik hemen
// uygulanır ve dosyaya yazılır (kalıcılık görevi 2 sn içinde diske kaydeder).
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define SETTINGS_FILE "/sistem/ayarlar.txt"

enum settings_result { SETTING_OK = 0, SETTING_UNKNOWN = -1, SETTING_INVALID = -2 };

void settings_load(void);                                   // açılışta: dosyayı oku, hepsini uygula
int settings_set(const char *key, const char *value);       // enum settings_result
bool settings_get(const char *key, char *out, size_t n);
int settings_count(void);
// i. ayar: anahtar, değer, açıklama, seçenekler (ör. "anka|gece|deniz" ya da "0-100")
bool settings_entry(int i, const char **key, const char **value, const char **desc, const char **choices);

// Uygulanan değerler (diğer modüller okur)
int settings_clock_offset_min(void);    // saat farkı (dakika), RTC'ye eklenir
bool settings_show_seconds(void);
