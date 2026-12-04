// cal: WAV dosyası çalar (PCM, 8/16 bit, mono/stereo, herhangi bir örnekleme hızı).
//   cal <dosya.wav>      Ctrl+C durdurur
// Ses kernel'e ~1 saniyelik parçalar halinde verilir; kernel sırayla çalar ve 48 kHz'e çevirir.
#include "anka.h"

#define MAX_WAV (16 << 20)

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

int main(int argc, char **argv) {
    if (argc < 2) { eprintf("Kullanım: cal <dosya.wav>\n"); return 1; }
    if (!ses_var()) { eprintf("cal: ses kartı yok\n"); return 1; }
    uint8_t *buf = malloc(MAX_WAV);
    if (!buf) { eprintf("cal: bellek yetersiz\n"); return 1; }
    long n = file_read(argv[1], buf, MAX_WAV);
    if (n < 0) { eprintf("cal: %s okunamadı\n", argv[1]); return 1; }
    if (n < 12 || memcmp(buf, "RIFF", 4) || memcmp(buf + 8, "WAVE", 4)) { eprintf("cal: WAV dosyası değil\n"); return 1; }

    int fmt = 0, ch = 0, bits = 0;
    uint32_t rate = 0, data_len = 0;
    const uint8_t *data = NULL;
    for (long off = 12; off + 8 <= n; ) {                      // parçaları (chunk) gez
        uint32_t len = le32(buf + off + 4);
        const uint8_t *body = buf + off + 8;
        if (!memcmp(buf + off, "fmt ", 4) && len >= 16) {
            fmt = le16(body); ch = le16(body + 2); rate = le32(body + 4); bits = le16(body + 14);
        } else if (!memcmp(buf + off, "data", 4)) {
            data = body;
            data_len = len;
            if ((long)(off + 8 + len) > n) data_len = (uint32_t)(n - off - 8);   // kesik dosya
            break;
        }
        off += 8 + len + (len & 1);
    }
    if (!data || fmt != 1) { eprintf("cal: desteklenmeyen biçim (sadece sıkıştırılmamış PCM)\n"); return 1; }
    if ((bits != 8 && bits != 16) || (ch != 1 && ch != 2)) { eprintf("cal: %d bit %d kanal desteklenmiyor\n", bits, ch); return 1; }

    uint32_t frame = (uint32_t)(bits / 8 * ch);
    uint32_t total_ms = (uint32_t)((uint64_t)data_len / frame * 1000 / rate);
    printf("Çalınıyor: %s  (%u Hz, %d bit, %s, %u.%u sn)  Ctrl+C durdurur\n", argv[1], rate, bits,
           ch == 2 ? "stereo" : "mono", total_ms / 1000, total_ms % 1000 / 100);
    uint32_t chunk = rate * frame;                              // ~1 sn
    uint32_t pos = 0;
    while (pos < data_len || ses_kalan_ms() > 0) {
        if (ctrl_c_pressed()) { ses_sustur(); printf("^C durduruldu\n"); return 130; }
        if (pos < data_len && ses_kalan_ms() < 1500) {          // kernel'deki sıra 1.5 sn'den azsa ekle
            uint32_t len = data_len - pos < chunk ? data_len - pos : chunk;
            len -= len % frame;
            if (!len) { pos = data_len; continue; }
            if (ses_pcm(data + pos, len, (int)rate, bits, ch, 90) < 0) { eprintf("cal: ses kartı reddetti\n"); return 1; }
            pos += len;
            uint32_t done_ms = (uint32_t)((uint64_t)pos / frame * 1000 / rate);
            printf("\r  %u.%u / %u.%u sn", done_ms / 1000, done_ms % 1000 / 100, total_ms / 1000, total_ms % 1000 / 100);
        }
        sleep_ms(100);
    }
    printf("\nBitti\n");
    return 0;
}
