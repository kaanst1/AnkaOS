// AnkaOS kullanıcı kütüphanesi: sistem çağrıları ve küçük bir libc.
// Sistem çağrısı numaraları kernel/include/syscall.h ile aynı olmalı.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdarg.h>

#define SYS_EXIT        0
#define SYS_WRITE       1
#define SYS_READ_KEY    2
#define SYS_SLEEP       3
#define SYS_UPTIME      4
#define SYS_GETPID      5
#define SYS_FILE_READ   6
#define SYS_FILE_WRITE  7
#define SYS_SYSINFO     8
#define SYS_SET_COLOR   9
#define SYS_TIME        10
#define SYS_KEY_READY   11
#define SYS_SBRK        12
#define SYS_SPAWN       13
#define SYS_WAIT        14
#define SYS_KILL        15
#define SYS_CHDIR       16
#define SYS_GETCWD      17
#define SYS_READDIR     18
#define SYS_STAT        19
#define SYS_MKDIR       20
#define SYS_UNLINK      21
#define SYS_PS          22
#define SYS_KCMD        23
#define SYS_KCMD_LIST   24
#define SYS_LOOKUP      25
#define SYS_CONNECT     26
#define SYS_SEND        27
#define SYS_RECV        28
#define SYS_CLOSE       29
#define SYS_PIPE        30
#define SYS_READ        31
#define SYS_SET_STDOUT  32
#define SYS_CTRL_C      33
#define SYS_NETINFO     34
#define SYS_RANDOM      35
#define SYS_WIN_CREATE  36
#define SYS_WIN_DRAW    37
#define SYS_WIN_EVENT   38
#define SYS_STDOUT_TTY  39
#define SYS_SOUND       40
#define SYS_SETTING     41
#define SYS_SET_STDERR  42
#define SYS_GETENV      43
#define SYS_SETENV      44
#define SYS_STDIN_TTY   45
#define SYS_SET_STDIN   46
#define SYS_CHILD_WAIT  47
#define SYS_CLIP_SET    48
#define SYS_CLIP_GET    49

// Hata kodları (negatif dönüş değerleri)
#define E_YOK        -1     // dosya/dizin yok
#define E_VAR        -2
#define E_DIZIN_DEGIL -3
#define E_DIZIN      -4
#define E_BOS_DEGIL  -5
#define E_GECERSIZ   -6
#define E_BELLEK     -7
#define E_MESGUL     -8
#define E_COCUK_YOK  -10
#define E_CALISIYOR  -11
#define E_ADRES      -14
#define E_KOMUT_YOK  -100

// Özel tuşlar (read_key)
#define TUS_YUKARI 0xE000
#define TUS_ASAGI  0xE001
#define TUS_SOL    0xE002
#define TUS_SAG    0xE003
#define TUS_BAS    0xE004   // Home
#define TUS_SON    0xE005   // End
#define TUS_SIL    0xE006   // Delete
#define TUS_SAYFA_YUKARI 0xE007
#define TUS_SAYFA_ASAGI  0xE008
#define TUS_SHIFT_TAB    0xE009
#define TUS_CTRL_TAB     0xE00A

static inline long syscall4(long n, long a, long b, long c, long d) {
    long r;
    register long r10 __asm__("r10") = d;
    __asm__ volatile ("int $0x80" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10) : "memory");
    return r;
}
static inline long syscall5(long n, long a, long b, long c, long d, long e) {
    long r;
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    __asm__ volatile ("int $0x80" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8) : "memory");
    return r;
}
static inline long syscall0(long n) { return syscall4(n, 0, 0, 0, 0); }
static inline long syscall1(long n, long a) { return syscall4(n, a, 0, 0, 0); }
static inline long syscall3(long n, long a, long b, long c) { return syscall4(n, a, b, c, 0); }

struct anka_sysinfo {
    uint64_t mem_total, mem_used;
    uint64_t uptime_ms;
    uint64_t tasks;
    char version[16];
    uint64_t cpus;          // çalışan işlemci sayısı
};

struct anka_time {
    uint16_t year;
    uint8_t month, day, hour, minute, second, reserved;
};

struct anka_dirent {
    char name[64];
    uint32_t type;          // 0 dosya, 1 dizin
    uint32_t reserved;
    uint64_t size;
    uint64_t mtime;         // Unix zamanı
};

struct anka_stat {
    uint32_t type;
    uint32_t reserved;
    uint64_t size;
    uint64_t mtime;
};

struct anka_task {
    uint64_t id;
    char name[24];
    uint32_t state;         // 0 hazır, 1 çalışıyor, 2 uyuyor, 3 bitti, 4 askıda
    uint32_t is_user;
    uint64_t cpu_ms;
    uint64_t mem_kb;        // kullanıcı adres alanı (kod, veri, yığın, sayfa tabloları); kernel görevinde 0
};

struct anka_setting {
    char key[16];
    char value[24];
    char desc[64];
    char choices[40];       // "a|b|c" ya da "0-100"
};

struct anka_netinfo {
    uint8_t up, configured, mac[6];
    uint32_t ip, mask, gateway, dns;     // ağ bayt sırası (ip & 0xFF = ilk oktet)
    uint64_t rx_packets, tx_packets;
    uint64_t rx_bytes, tx_bytes, rx_dropped;
    char nic_name[32];                  // ağ kartı modeli; "" = ağ kartı yok
};

#define E_BORU -32      // pipe'ın okuyanı kalmadı

// Sistem çağrıları
__attribute__((noreturn)) void exit(int code);
long write(const char *s, size_t len);
long write_err(const char *s, size_t len);                // standart hata (her zaman ekrana)
uint32_t read_key(void);                  // Unicode tuş; bekler. Ctrl+C = 3
bool key_ready(void);
void sleep_ms(uint64_t ms);
uint64_t uptime_ms(void);
long getpid(void);
long file_read(const char *path, void *buf, size_t max);              // okunan bayt ya da < 0
long file_write(const char *path, const void *data, size_t len, bool append);
void sysinfo(struct anka_sysinfo *out);
void set_color(uint32_t rgb);
void get_time(struct anka_time *out);
void *sbrk(long inc);
long spawn(const char *path, char **argv, int argc);      // pid ya da < 0
// stdin/stdout olarak verilen pipe uçlarıyla başlat (-1: klavye/ekran)
long spawn_io(const char *path, char **argv, int argc, int in, int out);
// Ağ
int net_lookup(const char *host, uint32_t *ip);           // 0 başarılı
int tcp_connect(uint32_t ip, uint16_t port, uint32_t timeout_ms);   // handle ya da < 0
long tcp_send(int h, const void *data, size_t len);
long tcp_recv(int h, void *buf, size_t max, uint32_t timeout_ms);  // 0 kapandı, -1 hata, -2 zaman aşımı
int close(int h);
void netinfo(struct anka_netinfo *out);
// Pipe ve standart giriş/çıkış
int pipe(int ends[2]);                                    // ends[0] okuma, ends[1] yazma
long read(int h, void *buf, size_t max, bool nonblock);   // h = -1: stdin. 0 EOF, -11 veri yok
long read_stdin(void *buf, size_t max);                   // bekleyerek
char *read_all(const char *path, size_t *len, long *err);  // dosyanın (path NULL: stdin'in) tamamı, sonu '\0'; NULL: hata (*err)
// Ses (bekleme yapmaz; sesler kernel'de karıştırılır)
#define DALGA_SINUS 0
#define DALGA_KARE  1
#define DALGA_GURULTU 2
bool ses_var(void);
int ses_ton(int frekans, int ms, int ses, int dalga, int gecikme_ms);    // ses 0-100
int ses_pcm(const void *veri, size_t bayt, int hiz, int bit, int kanal, int ses);  // arka arkaya sıralanır
int ses_kalan_ms(void);                                                   // sıradaki PCM'in kalan süresi
void ses_sustur(void);
// Kalıcı sistem ayarları (/sistem/ayarlar.txt): duvar, ses, klavye, saat_farki, saniye
int ayar_al(const char *ad, char *deger, size_t boyut);   // 0 başarılı
int ayar_yaz(const char *ad, const char *deger);          // 0 başarılı, -1 böyle ayar yok, -2 geçersiz değer
int ayar_bilgi(int i, struct anka_setting *out);          // i. ayar; -1: yok
bool stdout_is_tty(void);                                  // false: çıktı pipe/dosyaya gidiyor
bool stdin_is_tty(void);                                   // false: giriş pipe'tan geliyor
int set_stdout(int h);                                    // -1: ekran; önceki değeri döner (geri yüklemek için)
// Ortam değişkenleri (görev başına; başlatılan programlar kopyasını alır). getenv'in döndürdüğü
// metin bir sonraki getenv çağrısına kadar geçerli.
const char *getenv(const char *name);                       // yoksa NULL
int setenv(const char *name, const char *value);            // 0 ya da < 0
int unsetenv(const char *name);
long env_list(char *buf, size_t size);                      // "AD=değer\0..." blok; toplam uzunluk
int set_stdin(int h);                                     // okuma ucu ya da -1: klavye; önceki değeri döner
long clip_set(const char *text, size_t len);               // sistem panosuna yaz (UTF-8)
char *clip_get(size_t *len);
long inflate_raw(const void *in, size_t inlen, void *out, size_t cap, size_t *used);  // deflate açar; bayt ya da -1
uint32_t crc32(const void *data, size_t n, uint32_t crc);   // ilk çağrıda crc = 0                               // panonun kopyası (malloc, NUL ile biter) ya da boşsa NULL
long child_wait(uint32_t ms);                             // en fazla ms bekle; bir çocuk bitince hemen döner
int set_stderr(int h);                                    // -1: ekran, -2: stdout'u izle (2>&1); çocuklar devralır
bool ctrl_c_pressed(void);
int get_random(void *buf, size_t len);    // 1: donanım kaynağı (RDRAND), 0: zayıf yedek

// TLS (https) istemcisi: BearSSL, TLS 1.2, sertifika doğrulamalı (kök sertifikalar derlemede Mac'ten)
int tls_open(const char *host, uint32_t ip, uint16_t port);   // 0 başarılı, < 0 hata
long tls_write(const void *data, size_t len);
long tls_read(void *buf, size_t max);       // 0: bağlantı bitti, < 0 hata
void tls_close(void);
const char *tls_error(void);                // son hatanın açıklaması

// HTTP/HTTPS GET (HTTP/1.0, yönlendirme izlemez). 0: cevap alındı (durum koduna bak), < 0: hata
struct http_response {
    char *raw, *body;       // body: başlıklardan sonrası (raw içinde)
    size_t len;             // gövde uzunluğu
    int status;             // 200, 404...
    char status_line[64];   // "HTTP/1.1 200 OK"
    uint64_t ms;
};
int http_get(const char *url, struct http_response *out, bool verbose);  // verbose: TLS bilgi satırı
void http_free(struct http_response *r);
const char *http_error(void);
extern const char *http_user_agent;
// Ağ beklerken çağrılır (http_get/TLS): got >= 0 gelen bayt, -1 bekleme (~200 ms'de bir). false dönerse iptal.
// Pencereli programlar bununla beklerken çizer ve olaylara bakar (NULL: düz bekleme).
extern bool (*net_progress)(long got);   // istekteki User-Agent (varsayılan curl benzeri; Börü kendini tanıtır)
void sha256(const void *data, size_t len, uint8_t out[32]);
void sha256_hex(const void *data, size_t len, char out[65]);
extern bool anka_ignore_epipe;   // false ise boru kapanınca write programı sonlandırır (SIGPIPE gibi)
long wait_pid(long pid, bool block);                     // çıkış kodu; E_CALISIYOR / E_COCUK_YOK
int kill(long pid);
int chdir(const char *path);
int getcwd(char *buf, size_t size);
long readdir(const char *path, struct anka_dirent *out, size_t max);
int stat(const char *path, struct anka_stat *out);
int mkdir(const char *path, bool parents);
int unlink(const char *path, bool recursive);
long ps(struct anka_task *out, size_t max);
long kcmd(char **argv, int argc);                         // çekirdek komutu çalıştır
long kcmd_list(char *buf, size_t size);
const char *strerror(long err);
void unix_to_time(uint64_t secs, struct anka_time *t);

// libc
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
void *memmove(void *d, const void *s, size_t n);
int memcmp(const void *a, const void *b, size_t n);
int strncmp(const char *a, const char *b, size_t n);
char *strcpy(char *d, const char *s);
char *strchr(const char *s, int c);
void *memchr(const void *s, int c, size_t n);
char *strstr(const char *s, const char *needle);
char *strrchr(const char *s, int c);
size_t utf8_len(const char *s);           // karakter (bayt değil) sayısı
int utf8_encode(uint32_t cp, char *out);  // 1-3 bayt yazar
void *malloc(size_t n);
void *calloc(size_t n, size_t size);
void *realloc(void *p, size_t n);
void free(void *p);
void *memcpy(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
int atoi(const char *s);
void puts(const char *s);                 // sonuna satır sonu ekler
int printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int eprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   // standart hataya
int snprintf(char *buf, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
uint32_t rand(void);
void srand(uint32_t seed);

// ---- Pencereler ve çizim ----
#define EV_KEY   1      // a = Unicode tuş (TUS_* özel tuşlar dahil)
#define EV_DOWN  2      // fare düğmesine basıldı: a = x, b = y (içerik alanına göre), c = düğmeler
#define EV_UP    3
#define EV_MOVE  4      // basılıyken sürükleme
#define EV_CLOSE 5      // pencerenin kapat düğmesi
#define EV_WHEEL 6      // fare tekerleği: a = x, b = y, c = adım (pozitif: aşağı)
struct win_event { uint32_t type; int32_t a, b, c; };

int win_create(int w, int h, const char *title);                  // handle ya da < 0
int win_draw(int win, const uint32_t *pixels, int w, int h);      // pikseller 0xRRGGBB
int win_event(int win, struct win_event *ev, uint32_t timeout_ms); // 1 olay, 0 yok

// Program belleğinde çizim tuvali
struct canvas { uint32_t *px; int w, h; };
bool cv_init(struct canvas *c, int w, int h);
void cv_fill(struct canvas *c, int x, int y, int w, int h, uint32_t color);
void cv_disc(struct canvas *c, int cx, int cy, int r, uint32_t color);
int cv_text(struct canvas *c, int x, int y, const char *utf8, uint32_t color, int scale);  // genişlik
int cv_text_width(const char *utf8, int scale);
void cv_glyph(struct canvas *c, int x, int y, uint32_t codepoint, uint32_t fg);   // tek karakter (8x16), hızlı
uint32_t utf8_next(const char **s);                                              // UTF-8'den sonraki kod noktası
int utf8_put(char *out, uint32_t cp);                                            // kod noktasını yazar, bayt sayısı

// Renkler
#define RENK_NORMAL  0xE0DED4
#define RENK_TURUNCU 0xF48C06
#define RENK_YESIL   0x06D6A0
#define RENK_KIRMIZI 0xEF476F
#define RENK_MAVI    0x4CC9F0
#define RENK_SOLUK   0x8D8B85
#define RENK_SARI    0xFFD166

// ---- resim çözme (user/lib/resimcoz.c): PNG, JPEG (temel), BMP, PPM ----
struct anka_image { int w, h; uint32_t *px; const char *fmt; };   // px: 0xAARRGGBB satır satır (A = 255 opak)
bool image_decode(const uint8_t *d, size_t n, struct anka_image *im, uint32_t max_pixels);   // max 0: 4096x4096
const char *image_error(void);
