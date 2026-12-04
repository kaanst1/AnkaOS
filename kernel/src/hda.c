// Ses: Intel High Definition Audio (HDA) sürücüsü + yazılım karıştırıcı.
//
// HDA'da iki parça var:
//   denetleyici: PCI aygıtı; DMA ile bellekteki ses tamponunu codec'e akıtır ("akış", stream)
//   codec      : asıl ses yongası (ör. Realtek ALC); içinde "düğüm"ler (widget) var:
//                DAC (dijital->analog), karıştırıcı, seçici, pin (hoparlör/kulaklık jakı)
// Codec'e komutlar CORB halkasıyla gönderilir, cevaplar RIRB halkasından okunur.
// Sürücü her çıkış pininden geriye doğru bağlantı listelerini izleyip bir DAC bulur, yol
// üzerindeki sesleri açar (unmute), pini ve DAC'ı akışa bağlar.
//
// Çalma: 64 KiB'lık dairesel DMA tamponu sürekli döner (48 kHz, 16 bit, stereo). "ses" görevi
// 5 ms'de bir çalma konumunun ~40 ms önünü karıştırılmış seslerle (ton / PCM) doldurur;
// çalacak bir şey yoksa sessizlik yazar. Kesme kullanılmıyor.
#include <stddef.h>
#include "sound.h"
#include "pci.h"
#include "mm.h"
#include "sched.h"
#include "timer.h"
#include "kprintf.h"
#include "format.h"

#define memset __builtin_memset
#define memcpy __builtin_memcpy

// Denetleyici register'ları
#define GCAP      0x00
#define GCTL      0x08
#define STATESTS  0x0E
#define INTCTL    0x20
#define CORBLBASE 0x40
#define CORBUBASE 0x44
#define CORBWP    0x48
#define CORBRP    0x4A
#define CORBCTL   0x4C
#define CORBSIZE  0x4E
#define RIRBLBASE 0x50
#define RIRBUBASE 0x54
#define RIRBWP    0x58
#define RINTCNT   0x5A
#define RIRBCTL   0x5C
#define RIRBSTS   0x5D
#define RIRBSIZE  0x5E

// Akış tanımlayıcısı register'ları (sd tabanına göre)
#define SD_CTL   0x00
#define SD_LPIB  0x04
#define SD_CBL   0x08
#define SD_LVI   0x0C
#define SD_FMT   0x12
#define SD_BDPL  0x18
#define SD_BDPU  0x1C

#define RATE 48000
#define BUF_PAGES 16
#define BUF_BYTES (BUF_PAGES * 4096)
#define FRAME 4                       // 16 bit x 2 kanal
#define LEAD_BYTES (RATE * FRAME / 25)   // ~40 ms ileride dur
#define STREAM_TAG 1
#define FMT_48K_16_STEREO 0x0011

static volatile uint8_t *regs;
static volatile uint8_t *sd;          // kullandığımız çıkış akışı
static uint32_t *corb;
static uint64_t *rirb;
static uint16_t rirb_rp;
static int codec_addr = -1;
static bool ready;
static uint64_t buf_phys[BUF_PAGES];
static uint32_t wpos;                 // DMA tamponunda bir sonraki yazılacak bayt
static uint64_t frames_played;
static uint32_t master = 80;
static struct sound_info info;

static inline uint8_t  r8(uint32_t o)  { return *(volatile uint8_t *)(regs + o); }
static inline uint16_t r16(uint32_t o) { return *(volatile uint16_t *)(regs + o); }
static inline uint32_t r32(uint32_t o) { return *(volatile uint32_t *)(regs + o); }
static inline void w8(uint32_t o, uint8_t v)   { *(volatile uint8_t *)(regs + o) = v; }
static inline void w16(uint32_t o, uint16_t v) { *(volatile uint16_t *)(regs + o) = v; }
static inline void w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(regs + o) = v; }
static inline uint32_t sd32(uint32_t o) { return *(volatile uint32_t *)(sd + o); }
static inline void sdw32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(sd + o) = v; }
static inline void sdw16(uint32_t o, uint16_t v) { *(volatile uint16_t *)(sd + o) = v; }

static bool wait_bits32(uint32_t off, uint32_t mask, uint32_t want, int ms) {
    for (int i = 0; i < ms * 10; i++) {
        if ((r32(off) & mask) == want) return true;
        for (uint64_t end = timer_ticks() + 1; timer_ticks() < end && i % 10 == 9; ) task_yield();
    }
    return (r32(off) & mask) == want;
}

static void sleep_ms(uint64_t ms) { for (uint64_t end = timer_ticks() + ms; timer_ticks() < end; ) task_yield(); }

// ---- codec komutları (CORB/RIRB) ---------------------------------------------

static bool cmd(int nid, uint32_t verb, uint32_t *resp) {
    uint32_t c = ((uint32_t)codec_addr << 28) | ((uint32_t)nid << 20) | verb;
    uint16_t wp = (uint16_t)((r16(CORBWP) + 1) & 0xFF);
    corb[wp] = c;
    __asm__ volatile ("mfence" ::: "memory");
    w16(CORBWP, wp);
    for (int i = 0; i < 2000; i++) {                  // ~20 ms
        uint16_t rwp = r16(RIRBWP) & 0xFF;
        if (rwp != rirb_rp) {
            rirb_rp = (uint16_t)((rirb_rp + 1) & 0xFF);
            uint64_t e = rirb[rirb_rp];
            if (resp) *resp = (uint32_t)e;
            w8(RIRBSTS, 0x05);   // "cevap geldi" durumunu temizle: bazı denetleyiciler (QEMU dahil) yoksa durur
            return true;
        }
        if (i % 100 == 99) sleep_ms(1);
    }
    return false;
}
// 12 bitlik fiiller (8 bit yük) ve 4 bitlik fiiller (16 bit yük)
static uint32_t verb12(uint32_t v, uint32_t payload) { return (v << 8) | (payload & 0xFF); }
static uint32_t verb4(uint32_t v, uint32_t payload)  { return (v << 16) | (payload & 0xFFFF); }
static uint32_t param(int nid, uint32_t p) { uint32_t r = 0; cmd(nid, verb12(0xF00, p), &r); return r; }

#define P_NODE_COUNT 0x04
#define P_FG_TYPE    0x05
#define P_WCAPS      0x09
#define P_PINCAPS    0x0C
#define P_CONNLEN    0x0E
#define P_OUTAMP     0x12

#define W_OUTPUT 0
#define W_MIXER  2
#define W_SELECT 3
#define W_PIN    4

static int wtype(int nid) { return (int)((param(nid, P_WCAPS) >> 20) & 0xF); }

// Bağlantı listesi: nid'in girişlerine bağlı düğümler
static int conn_list(int nid, int *out, int max) {
    uint32_t len = param(nid, P_CONNLEN);
    bool longform = len & 0x80;
    int n = (int)(len & 0x7F), got = 0;
    for (int i = 0; i < n && got < max; i += longform ? 2 : 4) {
        uint32_t r = 0;
        cmd(nid, verb12(0xF02, (uint32_t)i), &r);
        for (int k = 0; k < (longform ? 2 : 4) && i + k < n && got < max; k++)
            out[got++] = longform ? (int)((r >> (16 * k)) & 0x7FFF) : (int)((r >> (8 * k)) & 0x7F);
    }
    return got;
}

// Pinden DAC'a yol (derinlik öncelikli). path[i] düğüm, sel[i] o düğümde seçilen giriş
static int path[8], sel[8], path_len;
static bool find_dac(int nid, int depth) {
    path[depth] = nid;
    int t = wtype(nid);
    if (t == W_OUTPUT) { path_len = depth + 1; return true; }
    if (depth >= 5 || (depth > 0 && t != W_MIXER && t != W_SELECT)) return false;
    int c[16];
    int n = conn_list(nid, c, 16);
    for (int i = 0; i < n; i++) {
        sel[depth] = i;
        if (find_dac(c[i], depth + 1)) return true;
    }
    return false;
}

static void unmute(int nid, int input_index) {
    uint32_t caps = param(nid, P_WCAPS);
    uint32_t ampcaps = param(nid, P_OUTAMP);
    uint32_t gain = ampcaps & 0x7F;                   // 0 dB noktası
    if (caps & (1u << 2)) cmd(nid, verb4(0x3, 0xB000 | gain), NULL);                       // çıkış: sol+sağ, sessiz değil
    if (caps & (1u << 1)) cmd(nid, verb4(0x3, 0x7000 | ((uint32_t)input_index << 8) | gain), NULL); // giriş
}

static const char *pin_name(uint32_t cfg) {
    switch ((cfg >> 20) & 0xF) {
    case 0: return "hat çıkışı";
    case 1: return "hoparlör";
    case 2: return "kulaklık";
    default: return "çıkış";
    }
}

// Ses fonksiyon grubundaki çıkış pinlerini DAC'lara bağla
static bool setup_codec(void) {
    uint32_t root = param(0, P_NODE_COUNT);
    int fg_start = (int)((root >> 16) & 0xFF), fg_count = (int)(root & 0xFF);
    uint32_t vid = param(0, 0x00);
    ksnprintf(info.codec, sizeof info.codec, "codec %d: %04x:%04x", codec_addr, vid >> 16, vid & 0xFFFF);
    int configured = 0;
    for (int fg = fg_start; fg < fg_start + fg_count; fg++) {
        if ((param(fg, P_FG_TYPE) & 0xFF) != 1) continue;   // ses fonksiyon grubu
        cmd(fg, verb12(0x705, 0), NULL);                   // güç: D0
        sleep_ms(10);
        uint32_t sub = param(fg, P_NODE_COUNT);
        int start = (int)((sub >> 16) & 0xFF), count = (int)(sub & 0xFF);
        // Önce hoparlör ve kulaklık, sonra hat çıkışı: her bağlı çıkış pinine sesi ver
        for (int pass = 0; pass < 2; pass++)
            for (int nid = start; nid < start + count; nid++) {
                if (wtype(nid) != W_PIN) continue;
                uint32_t pcaps = param(nid, P_PINCAPS);
                if (!(pcaps & (1u << 4))) continue;          // çıkış yeteneği yok
                uint32_t cfg = 0;
                cmd(nid, verb12(0xF1C, 0), &cfg);
                if ((cfg >> 30) == 1) continue;              // fiziksel bağlantı yok
                int dev = (int)((cfg >> 20) & 0xF);
                bool primary = dev == 1 || dev == 2;
                if ((pass == 0) != primary) continue;
                if (!find_dac(nid, 0)) continue;
                for (int i = 0; i < path_len; i++) {
                    int n = path[i];
                    cmd(n, verb12(0x705, 0), NULL);           // güç D0
                    if (i + 1 < path_len) {
                        int c[16];
                        if (conn_list(n, c, 16) > 1) cmd(n, verb12(0x701, (uint32_t)sel[i]), NULL);
                    }
                    unmute(n, i + 1 < path_len ? sel[i] : 0);
                }
                cmd(nid, verb12(0x707, 0x40 | ((pcaps & (1u << 3)) ? 0x80 : 0)), NULL);   // çıkış açık (+kulaklık)
                if (pcaps & (1u << 16)) cmd(nid, verb12(0x70C, 0x02), NULL);              // harici yükseltici (EAPD)
                int dac = path[path_len - 1];
                cmd(dac, verb4(0x2, FMT_48K_16_STEREO), NULL);
                cmd(dac, verb12(0x706, STREAM_TAG << 4), NULL);                           // akış 1, kanal 0
                if (!configured) { info.out_nid = nid; info.dac_nid = dac; info.pin_kind = pin_name(cfg); }
                configured++;
            }
    }
    return configured > 0;
}

// ---- karıştırıcı ---------------------------------------------------------------

#include "sine256.h"

#define MAX_VOICES 16
#define RAMP 96                        // 2 ms giriş/çıkış: tıklamasın

struct voice {
    bool used;
    int kind;                          // 0 ton, 1 PCM
    int wave;
    uint32_t phase, step;              // ton: 32 bit faz biriktiricisi
    uint32_t delay;                    // başlamadan önce beklenecek kare
    uint32_t pos, len;                 // kare
    uint32_t vol;                      // 0-100
    int16_t *pcm;                      // PCM: 48 kHz stereo
    uint32_t noise;
};
static struct voice voices[MAX_VOICES];

static struct voice *new_voice(void) {
    for (int i = 0; i < MAX_VOICES; i++) if (!voices[i].used) { memset(&voices[i], 0, sizeof voices[i]); return &voices[i]; }
    return NULL;
}

static void free_voice(struct voice *v) {
    if (v->pcm) kfree(v->pcm);
    v->pcm = NULL;
    v->used = false;
}

bool sound_tone(uint32_t freq, uint32_t ms, uint32_t volume, int wave, uint32_t delay_ms) {
    if (!ready || freq < 20 || freq > 20000 || !ms) return false;
    if (ms > 10000) ms = 10000;
    struct voice *v = new_voice();
    if (!v) return false;
    v->kind = 0;
    v->wave = wave;
    v->step = (uint32_t)(((uint64_t)freq << 32) / RATE);
    v->len = ms * (RATE / 1000);
    v->delay = delay_ms * (RATE / 1000);
    v->vol = volume > 100 ? 100 : volume;
    v->noise = 0x12345678u ^ freq;
    v->used = true;
    return true;
}

// Sıradaki PCM sesler arka arkaya çalsın: mevcut PCM'lerin bitişine kadar bekle
static uint32_t pcm_queue_end(void) {
    uint32_t end = 0;
    for (int i = 0; i < MAX_VOICES; i++) {
        struct voice *v = &voices[i];
        if (v->used && v->kind == 1) {
            uint32_t e = v->delay + (v->len - v->pos);
            if (e > end) end = e;
        }
    }
    return end;
}

static int16_t sample_at(const uint8_t *d, uint32_t idx, int bits) {
    if (bits == 8) return (int16_t)(((int)d[idx] - 128) << 8);
    return (int16_t)(d[idx * 2] | d[idx * 2 + 1] << 8);
}

bool sound_pcm(const void *data, uint32_t bytes, uint32_t rate, int bits, int channels, uint32_t volume) {
    if (!ready || (bits != 8 && bits != 16) || (channels != 1 && channels != 2) || rate < 4000 || rate > 96000) return false;
    uint32_t in_frames = bytes / (uint32_t)(bits / 8 * channels);
    if (!in_frames) return false;
    uint64_t out_frames = (uint64_t)in_frames * RATE / rate;
    if (out_frames > (uint64_t)RATE * 60) return false;   // tek seferde en fazla 60 sn
    int16_t *out = kmalloc((size_t)out_frames * FRAME);
    if (!out) return false;
    const uint8_t *d = data;
    // Doğrusal ara değerleme ile 48 kHz'e çevir (16.16 sabit nokta konum)
    uint64_t stepfx = ((uint64_t)rate << 16) / RATE;
    for (uint64_t i = 0; i < out_frames; i++) {
        uint64_t p = i * stepfx;
        uint32_t k = (uint32_t)(p >> 16), frac = (uint32_t)(p & 0xFFFF);
        uint32_t k2 = k + 1 < in_frames ? k + 1 : k;
        for (int ch = 0; ch < 2; ch++) {
            int c = channels == 2 ? ch : 0;
            int32_t a = sample_at(d, k * (uint32_t)channels + (uint32_t)c, bits);
            int32_t b = sample_at(d, k2 * (uint32_t)channels + (uint32_t)c, bits);
            out[i * 2 + (uint64_t)ch] = (int16_t)(a + (((b - a) * (int32_t)frac) >> 16));
        }
    }
    uint32_t delay = pcm_queue_end();
    struct voice *v = new_voice();
    if (!v) { kfree(out); return false; }
    v->kind = 1;
    v->pcm = out;
    v->len = (uint32_t)out_frames;
    v->delay = delay;
    v->vol = volume > 100 ? 100 : volume;
    v->used = true;
    return true;
}

void sound_stop(void) {
    for (int i = 0; i < MAX_VOICES; i++) if (voices[i].used) free_voice(&voices[i]);
}

int sound_active_voices(void) {
    int n = 0;
    for (int i = 0; i < MAX_VOICES; i++) n += voices[i].used;
    return n;
}

// Kalan PCM süresi (ms): çalar programlar tamponu bununla doldurur
uint32_t sound_pcm_pending_ms(void) { return pcm_queue_end() / (RATE / 1000); }

static int32_t tone_sample(struct voice *v) {
    int32_t s;
    switch (v->wave) {
    case SOUND_SQUARE: s = (v->phase >> 31) ? -12000 : 12000; break;
    case SOUND_NOISE:  v->noise = v->noise * 1664525u + 1013904223u; s = (int32_t)(v->noise >> 16) - 32768; s /= 2; break;
    default:           s = sine256[v->phase >> 24]; break;
    }
    v->phase += v->step;
    // Zarf: başta ve sonda yumuşak geçiş
    uint32_t left = v->len - v->pos;
    if (v->pos < RAMP) s = s * (int32_t)v->pos / RAMP;
    else if (left < RAMP) s = s * (int32_t)left / RAMP;
    return s;
}

// frames kare üretip dst'ye (stereo 16 bit) yazar
static void mix(int16_t *dst, uint32_t frames) {
    for (uint32_t f = 0; f < frames; f++) {
        int32_t l = 0, r = 0;
        for (int i = 0; i < MAX_VOICES; i++) {
            struct voice *v = &voices[i];
            if (!v->used) continue;
            if (v->delay) { v->delay--; continue; }
            int32_t sl, sr;
            if (v->kind == 0) { sl = sr = tone_sample(v) / 2; }
            else { sl = v->pcm[v->pos * 2]; sr = v->pcm[v->pos * 2 + 1]; }
            l += sl * (int32_t)v->vol / 100;
            r += sr * (int32_t)v->vol / 100;
            if (++v->pos >= v->len) free_voice(v);
        }
        l = l * (int32_t)master / 100;
        r = r * (int32_t)master / 100;
        if (l > 32767) l = 32767; else if (l < -32768) l = -32768;
        if (r > 32767) r = 32767; else if (r < -32768) r = -32768;
        dst[f * 2] = (int16_t)l;
        dst[f * 2 + 1] = (int16_t)r;
    }
}

// DMA tamponuna yaz (sayfalara bölünmüş)
static void write_ring(uint32_t pos, const int16_t *src, uint32_t bytes) {
    const uint8_t *s = (const uint8_t *)src;
    while (bytes) {
        uint32_t page = pos / 4096, off = pos % 4096, n = 4096 - off;
        if (n > bytes) n = bytes;
        memcpy((uint8_t *)phys_to_virt(buf_phys[page]) + off, s, n);
        s += n; bytes -= n; pos = (pos + n) % BUF_BYTES;
    }
}

static void sound_task(void *arg) {
    (void)arg;
    static int16_t chunk[1024 * 2];
    for (;;) {
        uint32_t play = sd32(SD_LPIB) % BUF_BYTES;
        uint32_t lead = (wpos - play + BUF_BYTES) % BUF_BYTES;
        if (lead > BUF_BYTES / 2) { wpos = (play + 1024) % BUF_BYTES; lead = 1024; }   // geride kaldık
        while (lead < LEAD_BYTES) {
            uint32_t frames = (LEAD_BYTES - lead) / FRAME;
            if (frames > 1024) frames = 1024;
            mix(chunk, frames);
            write_ring(wpos, chunk, frames * FRAME);
            wpos = (wpos + frames * FRAME) % BUF_BYTES;
            lead += frames * FRAME;
            frames_played += frames;
        }
        task_sleep_ms(5);
    }
}

// ---- kurulum -----------------------------------------------------------------

bool sound_init(void) {
    const struct pci_device *d = NULL;
    for (int i = 0; i < pci_count(); i++) {
        const struct pci_device *p = pci_get(i);
        if (p->class_code == 0x04 && p->subclass == 0x03) { d = p; break; }
    }
    if (!d) return false;
    pci_enable_bus_master(d);
    uint32_t bar0 = pci_read32(d, 0x10);
    uint64_t phys = bar0 & ~0xFULL;
    if ((bar0 & 0x6) == 0x4) phys |= (uint64_t)pci_read32(d, 0x14) << 32;
    regs = vmm_map_mmio(phys, 0x4000);
    if (!regs) return false;

    // Denetleyiciyi sıfırla ve codec'lerin kendini tanıtmasını bekle
    w32(GCTL, r32(GCTL) & ~1u);
    if (!wait_bits32(GCTL, 1, 0, 100)) return false;
    sleep_ms(1);
    w32(GCTL, r32(GCTL) | 1);
    if (!wait_bits32(GCTL, 1, 1, 100)) return false;
    sleep_ms(2);
    w32(INTCTL, 0);                                   // kesme yok
    uint16_t codecs = r16(STATESTS);
    for (int i = 0; i < 15; i++) if (codecs & (1u << i)) { codec_addr = i; break; }
    if (codec_addr < 0) { klog_warn("Ses: HDA denetleyici var ama codec yok"); return false; }

    // CORB (komut) ve RIRB (cevap) halkaları: 256 giriş
    uint64_t cp = pmm_alloc(), rp = pmm_alloc();
    if (!cp || !rp) return false;
    corb = phys_to_virt(cp);
    rirb = phys_to_virt(rp);
    memset(corb, 0, 4096);
    memset(rirb, 0, 4096);
    w8(CORBCTL, 0);
    w8(RIRBCTL, 0);
    sleep_ms(1);
    w32(CORBLBASE, (uint32_t)cp);
    w32(CORBUBASE, (uint32_t)(cp >> 32));
    w8(CORBSIZE, (r8(CORBSIZE) & ~3u) | 2);
    w16(CORBRP, 0x8000);                              // okuma işaretçisini sıfırla
    for (int i = 0; i < 100 && !(r16(CORBRP) & 0x8000); i++) sleep_ms(1);
    w16(CORBRP, 0);
    for (int i = 0; i < 100 && (r16(CORBRP) & 0x8000); i++) sleep_ms(1);
    w16(CORBWP, 0);
    w32(RIRBLBASE, (uint32_t)rp);
    w32(RIRBUBASE, (uint32_t)(rp >> 32));
    w8(RIRBSIZE, (r8(RIRBSIZE) & ~3u) | 2);
    w16(RIRBWP, 0x8000);
    w16(RINTCNT, 0xFF);
    rirb_rp = 0;
    w8(CORBCTL, 2);
    w8(RIRBCTL, 2);
    sleep_ms(1);

    if (!setup_codec()) { klog_warn("Ses: %s, kullanılabilir çıkış bulunamadı", info.codec); return false; }

    // Çıkış akışı: giriş akışlarından sonraki ilk tanımlayıcı
    uint16_t gcap = r16(GCAP);
    int iss = (gcap >> 8) & 0xF, oss = (gcap >> 12) & 0xF;
    if (!oss) return false;
    sd = regs + 0x80 + 0x20 * (uint32_t)iss;
    sdw32(SD_CTL, sd32(SD_CTL) & ~2u);                // durdur
    sdw32(SD_CTL, sd32(SD_CTL) | 1);                  // sıfırla
    for (int i = 0; i < 100 && !(sd32(SD_CTL) & 1); i++) sleep_ms(1);
    sdw32(SD_CTL, sd32(SD_CTL) & ~1u);
    for (int i = 0; i < 100 && (sd32(SD_CTL) & 1); i++) sleep_ms(1);

    // Tampon tanım listesi (BDL): her giriş bir 4 KiB'lık sayfa
    uint64_t bdl_phys = pmm_alloc();
    if (!bdl_phys) return false;
    uint32_t *bdl = phys_to_virt(bdl_phys);
    memset(bdl, 0, 4096);
    for (int i = 0; i < BUF_PAGES; i++) {
        buf_phys[i] = pmm_alloc();
        if (!buf_phys[i]) return false;
        memset(phys_to_virt(buf_phys[i]), 0, 4096);
        bdl[i * 4 + 0] = (uint32_t)buf_phys[i];
        bdl[i * 4 + 1] = (uint32_t)(buf_phys[i] >> 32);
        bdl[i * 4 + 2] = 4096;
        bdl[i * 4 + 3] = 0;
    }
    sdw32(SD_BDPL, (uint32_t)bdl_phys);
    sdw32(SD_BDPU, (uint32_t)(bdl_phys >> 32));
    sdw32(SD_CBL, BUF_BYTES);
    sdw16(SD_LVI, BUF_PAGES - 1);
    sdw16(SD_FMT, FMT_48K_16_STEREO);
    sdw32(SD_CTL, (sd32(SD_CTL) & ~0xF00000u) | ((uint32_t)STREAM_TAG << 20));
    wpos = 0;
    sdw32(SD_CTL, sd32(SD_CTL) | 2);                  // çal (RUN)

    ready = true;
    info.present = true;
    task_create("ses", sound_task, NULL, false);
    return true;
}

bool sound_ready(void) { return ready; }
void sound_set_master(uint32_t v) { master = v > 100 ? 100 : v; }
uint32_t sound_get_master(void) { return master; }
void sound_get_info(struct sound_info *out) { *out = info; out->frames_played = frames_played; }
