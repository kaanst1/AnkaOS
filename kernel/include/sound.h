#pragma once
#include <stdint.h>
#include <stdbool.h>

// Ses: Intel HD Audio (HDA) denetleyici + codec, 48 kHz 16 bit stereo çıkış, yazılım karıştırıcı.
bool sound_init(void);                       // HDA bulunup çıkış yolu kurulduysa true
bool sound_ready(void);

// Dalga biçimleri
#define SOUND_SINE   0
#define SOUND_SQUARE 1
#define SOUND_NOISE  2
// Ton çal (beklemez): frekans Hz, süre ms, ses 0-100, dalga biçimi, gecikme ms (sıralı melodi için)
bool sound_tone(uint32_t freq, uint32_t ms, uint32_t volume, int wave, uint32_t delay_ms);
// PCM çal (veri kopyalanır): 8/16 bit, 1/2 kanal, herhangi bir örnekleme hızı (48 kHz'e çevrilir)
bool sound_pcm(const void *data, uint32_t bytes, uint32_t rate, int bits, int channels, uint32_t volume);
void sound_stop(void);                       // tüm sesleri sustur
void sound_set_master(uint32_t volume);      // ana ses 0-100
uint32_t sound_get_master(void);
int sound_active_voices(void);

struct sound_info {
    bool present;
    char codec[48];                          // ör. "codec 0: 1af4:0022"
    int out_nid, dac_nid;                    // seçilen çıkış pini ve DAC düğümü
    const char *pin_kind;                    // "hoparlör", "kulaklık", "hat çıkışı"
    uint64_t frames_played;
};
void sound_get_info(struct sound_info *out);
uint32_t sound_pcm_pending_ms(void);         // sıradaki PCM seslerin kalan süresi
