// AnkaOS kullanıcı kütüphanesi.
#include "anka.h"
#include "format.h"   // kernel ile ortak printf biçimlendiricisi (kernel/src/format.c)
#include "memops.h"  // memcpy/memset/memmove gövdeleri (kernel ile ortak)

void exit(int code) { syscall1(SYS_EXIT, code); for (;;) {} }
bool anka_ignore_epipe;
long write(const char *s, size_t len) {
    long r = syscall3(SYS_WRITE, (long)s, (long)len, 0);
    if (r == E_BORU && !anka_ignore_epipe) exit(141);    // okuyan yok: Unix'teki SIGPIPE gibi çık
    return r;
}
long write_err(const char *s, size_t len) { return syscall3(SYS_WRITE, (long)s, (long)len, 2); }
uint32_t read_key(void) { return (uint32_t)syscall0(SYS_READ_KEY); }
bool key_ready(void) { return syscall0(SYS_KEY_READY) != 0; }
void sleep_ms(uint64_t ms) { syscall1(SYS_SLEEP, (long)ms); }
uint64_t uptime_ms(void) { return (uint64_t)syscall0(SYS_UPTIME); }
long getpid(void) { return syscall0(SYS_GETPID); }
long file_read(const char *p, void *b, size_t m) { return syscall3(SYS_FILE_READ, (long)p, (long)b, (long)m); }
long file_write(const char *p, const void *d, size_t n, bool a) {
    return syscall4(SYS_FILE_WRITE, (long)p, (long)d, (long)n, a);
}
void sysinfo(struct anka_sysinfo *o) { syscall1(SYS_SYSINFO, (long)o); }
void set_color(uint32_t rgb) { syscall1(SYS_SET_COLOR, (long)rgb); }
void get_time(struct anka_time *o) { syscall1(SYS_TIME, (long)o); }

void *sbrk(long inc) { return (void *)syscall1(SYS_SBRK, inc); }
long spawn(const char *p, char **argv, int argc) { return syscall3(SYS_SPAWN, (long)p, (long)argv, argc); }
long spawn_io(const char *p, char **argv, int argc, int in, int out) {
    return syscall5(SYS_SPAWN, (long)p, (long)argv, argc, in + 1, out + 1);
}
int net_lookup(const char *host, uint32_t *ip) { return (int)syscall3(SYS_LOOKUP, (long)host, (long)ip, 0); }
int tcp_connect(uint32_t ip, uint16_t port, uint32_t t) { return (int)syscall3(SYS_CONNECT, ip, port, t); }
long tcp_send(int h, const void *d, size_t n) { return syscall3(SYS_SEND, h, (long)d, (long)n); }
long tcp_recv(int h, void *b, size_t m, uint32_t t) { return syscall4(SYS_RECV, h, (long)b, (long)m, t); }
int close(int h) { return (int)syscall1(SYS_CLOSE, h); }
void netinfo(struct anka_netinfo *o) { syscall1(SYS_NETINFO, (long)o); }
int pipe(int ends[2]) { return (int)syscall1(SYS_PIPE, (long)ends); }
long read(int h, void *b, size_t m, bool nb) { return syscall4(SYS_READ, h, (long)b, (long)m, nb); }
long read_stdin(void *b, size_t m) { return read(-1, b, m, false); }

char *read_all(const char *path, size_t *len, long *err) {
    *len = 0;
    *err = 0;
    if (path) {
        struct anka_stat st;
        long r = stat(path, &st);
        if (r == 0 && st.type == 1) r = E_DIZIN;
        if (r < 0) { *err = r; return NULL; }
        char *b = malloc((size_t)st.size + 1);
        if (!b) { *err = E_BELLEK; return NULL; }
        long n = file_read(path, b, (size_t)st.size);
        if (n < 0) { free(b); *err = n; return NULL; }
        b[n] = '\0';
        *len = (size_t)n;
        return b;
    }
    size_t cap = 4096;
    char *b = malloc(cap);
    if (!b) { *err = E_BELLEK; return NULL; }
    for (;;) {
        if (*len + 1024 + 1 > cap) {
            char *nb = realloc(b, cap * 2);
            if (!nb) { free(b); *err = E_BELLEK; return NULL; }
            b = nb;
            cap *= 2;
        }
        long n = read_stdin(b + *len, 1024);
        if (n <= 0) break;
        *len += (size_t)n;
    }
    b[*len] = '\0';
    return b;
}
int set_stdout(int h) { return (int)syscall1(SYS_SET_STDOUT, h); }
const char *getenv(const char *name) {
    static char val[1024];
    if (!name || !*name) return NULL;
    return syscall3(SYS_GETENV, (long)name, (long)val, sizeof val) < 0 ? NULL : val;
}
int setenv(const char *name, const char *value) { return (int)syscall3(SYS_SETENV, (long)name, (long)value, 0); }
int unsetenv(const char *name) { return (int)syscall3(SYS_SETENV, (long)name, 0, 0); }
long env_list(char *buf, size_t size) { return syscall3(SYS_GETENV, 0, (long)buf, (long)size); }
int set_stdin(int h) { return (int)syscall1(SYS_SET_STDIN, h); }
long child_wait(uint32_t ms) { return syscall1(SYS_CHILD_WAIT, ms); }
long clip_set(const char *text, size_t len) { return syscall3(SYS_CLIP_SET, (long)text, (long)len, 0); }
char *clip_get(size_t *len) {
    for (;;) {                                  // araya başka bir yazma girerse yeniden dene
        long n = syscall3(SYS_CLIP_GET, 0, 0, 0);
        if (n <= 0) { if (len) *len = 0; return NULL; }
        char *b = malloc((size_t)n + 1);
        if (!b) return NULL;
        long m = syscall3(SYS_CLIP_GET, (long)b, n, 0);
        if (m != n) { free(b); continue; }
        b[n] = 0;
        if (len) *len = (size_t)n;
        return b;
    }
}
int set_stderr(int h) { return (int)syscall1(SYS_SET_STDERR, h); }
bool stdout_is_tty(void) { return syscall0(SYS_STDOUT_TTY) != 0; }
bool stdin_is_tty(void) { return syscall0(SYS_STDIN_TTY) != 0; }
bool ses_var(void) { return syscall1(SYS_SOUND, 4) == 1; }
int ses_ton(int f, int ms, int v, int w, int d) { return (int)syscall5(SYS_SOUND, 0, f, ms, (v & 0xFF) | (w & 0xFF) << 8, d); }
int ses_pcm(const void *p, size_t n, int hz, int bits, int ch, int v) {
    return (int)syscall5(SYS_SOUND, 1, (long)p, (long)n, hz, (bits & 0xFF) | (ch & 0xFF) << 8 | (v & 0xFF) << 16);
}
int ses_kalan_ms(void) { return (int)syscall1(SYS_SOUND, 3); }
void ses_sustur(void) { syscall1(SYS_SOUND, 2); }
bool ctrl_c_pressed(void) { return syscall0(SYS_CTRL_C) != 0; }
int get_random(void *b, size_t n) { return (int)syscall3(SYS_RANDOM, (long)b, (long)n, 0); }
void *memmove(void *d, const void *s, size_t n) { return memops_move(d, s, n); }
int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *p = a, *q = b;
    for (size_t i = 0; i < n; i++) if (p[i] != q[i]) return p[i] - q[i];
    return 0;
}
long wait_pid(long pid, bool block) { return syscall3(SYS_WAIT, pid, block, 0); }
int kill(long pid) { return (int)syscall1(SYS_KILL, pid); }
int chdir(const char *p) { return (int)syscall1(SYS_CHDIR, (long)p); }
int getcwd(char *b, size_t n) { return (int)syscall3(SYS_GETCWD, (long)b, (long)n, 0); }
long readdir(const char *p, struct anka_dirent *o, size_t m) { return syscall3(SYS_READDIR, (long)p, (long)o, (long)m); }
int stat(const char *p, struct anka_stat *o) { return (int)syscall3(SYS_STAT, (long)p, (long)o, 0); }
int mkdir(const char *p, bool parents) { return (int)syscall3(SYS_MKDIR, (long)p, parents, 0); }
int unlink(const char *p, bool rec) { return (int)syscall3(SYS_UNLINK, (long)p, rec, 0); }
long ps(struct anka_task *o, size_t m) { return syscall3(SYS_PS, (long)o, (long)m, 0); }
long kcmd(char **argv, int argc) { return syscall3(SYS_KCMD, (long)argv, argc, 0); }
long kcmd_list(char *b, size_t n) { return syscall3(SYS_KCMD_LIST, (long)b, (long)n, 0); }

const char *strerror(long e) {
    switch (e) {
    case E_YOK:         return "böyle bir dosya ya da dizin yok";
    case E_VAR:         return "zaten var";
    case E_DIZIN_DEGIL: return "dizin değil";
    case E_DIZIN:       return "bu bir dizin";
    case E_BOS_DEGIL:   return "dizin boş değil (rm -r kullan)";
    case E_GECERSIZ:    return "geçersiz ad";
    case E_BELLEK:      return "bellek yetersiz";
    case E_MESGUL:      return "kullanımda (bir programın çalışma dizini)";
    case E_ADRES:       return "geçersiz adres";
    default:            return "hata";
    }
}

void unix_to_time(uint64_t secs, struct anka_time *t) {
    int64_t z = (int64_t)(secs / 86400) + 719468;
    uint64_t rem = secs % 86400;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned m = mp < 10 ? mp + 3 : mp - 9;
    t->year = (uint16_t)(yoe + era * 400 + (m <= 2));
    t->month = (uint8_t)m;
    t->day = (uint8_t)(doy - (153 * mp + 2) / 5 + 1);
    t->hour = (uint8_t)(rem / 3600);
    t->minute = (uint8_t)(rem / 60 % 60);
    t->second = (uint8_t)(rem % 60);
}

size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}
int strncmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i] || !a[i]) return (unsigned char)a[i] - (unsigned char)b[i];
    }
    return 0;
}
char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) {} return r; }
char *strstr(const char *s, const char *needle) {
    size_t n = strlen(needle);
    for (; *s; s++) if (!strncmp(s, needle, n)) return (char *)s;
    return n ? NULL : (char *)s;
}
void *memchr(const void *s, int c, size_t n) {
    const unsigned char *p = s;
    for (size_t i = 0; i < n; i++) if (p[i] == (unsigned char)c) return (void *)(p + i);
    return NULL;
}

char *strchr(const char *s, int c) {
    for (; *s; s++) if (*s == (char)c) return (char *)s;
    return c == 0 ? (char *)s : NULL;
}
size_t utf8_len(const char *s) {
    size_t n = 0;
    for (; *s; s++) if (((unsigned char)*s & 0xC0) != 0x80) n++;
    return n;
}
int utf8_encode(uint32_t cp, char *o) {
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | (cp >> 6)); o[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    o[0] = (char)(0xE0 | (cp >> 12)); o[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); o[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
}

// ---- malloc: first-fit, boş bloklar birleşir, yer yoksa sbrk ile büyür ----

struct mblock { size_t size; struct mblock *next; int free; int magic; };
#define MMAGIC 0x414E4B41
static struct mblock *mhead, *mtail;

void *malloc(size_t n) {
    if (n == 0) n = 1;
    n = (n + 15) & ~(size_t)15;
    for (struct mblock *b = mhead; b; b = b->next) {
        if (!b->free || b->size < n) continue;
        if (b->size >= n + sizeof(struct mblock) + 32) {     // böl
            struct mblock *r = (struct mblock *)((char *)(b + 1) + n);
            r->size = b->size - n - sizeof(struct mblock);
            r->next = b->next;
            r->free = 1;
            r->magic = MMAGIC;
            b->next = r;
            if (mtail == b) mtail = r;
            b->size = n;
        }
        b->free = 0;
        return b + 1;
    }
    size_t grow = n + sizeof(struct mblock);
    if (grow < 16384) grow = 16384;
    struct mblock *b = sbrk((long)grow);
    if ((long)b < 0) return NULL;
    b->size = grow - sizeof(struct mblock);
    b->next = NULL;
    b->free = 1;
    b->magic = MMAGIC;
    if (mtail) mtail->next = b; else mhead = b;
    mtail = b;
    return malloc(n);   // yeni blokta tekrar dene (bölünür)
}

void free(void *p) {
    if (!p) return;
    struct mblock *b = (struct mblock *)p - 1;
    if (b->magic != MMAGIC || b->free) return;
    b->free = 1;
    // Fiziksel olarak bitişik boş komşularla birleş
    for (struct mblock *c = mhead; c; c = c->next) {
        while (c->free && c->next && c->next->free && (char *)(c + 1) + c->size == (char *)c->next) {
            if (mtail == c->next) mtail = c;
            c->size += sizeof(struct mblock) + c->next->size;
            c->next = c->next->next;
        }
    }
}

void *calloc(size_t n, size_t size) {
    void *p = malloc(n * size);
    if (p) memset(p, 0, n * size);
    return p;
}

void *realloc(void *p, size_t n) {
    if (!p) return malloc(n);
    struct mblock *b = (struct mblock *)p - 1;
    if (b->size >= n) return p;
    void *q = malloc(n);
    if (q) { memcpy(q, p, b->size); free(p); }
    return q;
}

void *memcpy(void *d, const void *s, size_t n) { return memops_copy(d, s, n); }
void *memset(void *d, int c, size_t n) { return memops_set(d, c, n); }
int atoi(const char *s) {
    int v = 0, neg = 0;
    if (*s == '-') { neg = 1; s++; }
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return neg ? -v : v;
}
void puts(const char *s) { write(s, strlen(s)); write("\n", 1); }

int printf(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = kvsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    write(buf, strlen(buf));
    return n;
}

// Standart hataya yazar: çıktı bir boruya/dosyaya yönlendirilmiş olsa da ekrana gider
int eprintf(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = kvsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    write_err(buf, strlen(buf));
    return n;
}

int snprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = kvsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}

static uint32_t rng = 2463534242u;
void srand(uint32_t seed) { rng = seed ? seed : 1; }
uint32_t rand(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }

int ayar_al(const char *ad, char *deger, size_t boyut) { return (int)syscall4(SYS_SETTING, 0, (long)ad, (long)deger, (long)boyut); }
int ayar_yaz(const char *ad, const char *deger) { return (int)syscall4(SYS_SETTING, 1, (long)ad, (long)deger, 0); }
int ayar_bilgi(int i, struct anka_setting *out) { return (int)syscall4(SYS_SETTING, 2, i, (long)out, 0); }

char *strrchr(const char *s, int c) {
    const char *last = NULL;
    for (;; s++) {
        if (*s == (char)c) last = s;
        if (!*s) return (char *)last;
    }
}
