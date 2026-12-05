// zamanla: komutları belirli zamanlarda çalıştırır (cron benzeri).
//
//   zamanla                         görevler, sonraki çalışma zamanları ve servisin durumu
//   zamanla ekle <zaman> <komut>    görev ekle (komut kabukla çalışır: boru, ;, $( ) olabilir)
//   zamanla sil <no>                görevi sil
//   zamanla gunluk [satır]          son çıktılar (/sistem/zamanla.log)
//   zamanla sonraki <zaman> [YYYY-AA-GG SS:DD]   ifadenin sonraki 3 çalışma zamanı (denemek için)
//   zamanla -d                      servis (açılışta kernel başlatır)
//
// Zaman biçimleri:
//   dakika saat gün ay haftanın-günü   cron gibi: *  5  1-5  */15  0-30/10  1,15  (hafta günü 0/7 pazar, 1 pazartesi)
//   @her <n>sn|dk|sa|gun                 aralıkla (servis başladıktan n süre sonra ilk kez)
//   @acilis                              her açılışta bir kez
// Görevler /sistem/zamanla.txt dosyasında (satır başına "zaman komut"; # yorum). Servis dosyayı her
// saniye denetler, değişince yeniden okur. Her çalıştırma günlüğe tarih ve komutla yazılır;
// komutun çıktısı ve hataları da günlüğe gider.
#include "anka.h"

#define GOREVLER "/sistem/zamanla.txt"
#define GUNLUK   "/sistem/zamanla.log"
#define GUNLUK_MAX 32768
#define MAXG     32

enum { CRON, HER, ACILIS };
struct gorev {
    int kind;
    uint64_t min, hour, dom, mon, dow;          // izinli değerler (bit maskesi)
    bool dom_star, dow_star;
    uint64_t period_ms, next_ms;                // HER
    char line[256];                             // dosyadaki satır (zaman + komut)
    const char *cmd;                            // line içinde komutun başı
};
static struct gorev g[MAXG];
static int ng;
static char perr[96];                           // son ayrıştırma hatası

// ---- tarih hesapları (yerel saat, saniye cinsinden "yerel Unix zamanı") ----------------
static int64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}
static uint64_t to_secs(const struct anka_time *t) {
    return (uint64_t)days_from_civil(t->year, t->month, t->day) * 86400 + t->hour * 3600u + t->minute * 60u + t->second;
}
static uint64_t now_secs(void) {
    struct anka_time t;
    get_time(&t);
    return to_secs(&t);
}
static int weekday(uint64_t secs) { return (int)((secs / 86400 + 4) % 7); }   // 1970-01-01 perşembe; 0 = pazar

static void fmt_time(uint64_t secs, char *b, size_t n) {
    struct anka_time t;
    unix_to_time(secs, &t);
    static const char *gun[7] = { "Pz", "Pt", "Sa", "Ça", "Pe", "Cu", "Ct" };
    snprintf(b, n, "%02u.%02u.%04u %s %02u:%02u", t.day, t.month, t.year, gun[weekday(secs)], t.hour, t.minute);
}

// ---- ayrıştırma ---------------------------------------------------------------------
static bool num(const char **p, int *v) {
    if (**p < '0' || **p > '9') return false;
    *v = 0;
    while (**p >= '0' && **p <= '9') *v = *v * 10 + (*(*p)++ - '0');
    return true;
}

// Bir cron alanı: "*", "*/n", "a", "a-b", "a-b/n", virgülle liste
static bool field(const char *s, int lo, int hi, uint64_t *mask, bool *star, const char *name) {
    *mask = 0;
    *star = !strcmp(s, "*");
    const char *p = s;
    for (;;) {
        int a, b, step = 1;
        if (*p == '*') { p++; a = lo; b = hi; }
        else {
            if (!num(&p, &a)) goto bad;
            b = a;
            if (*p == '-') { p++; if (!num(&p, &b)) goto bad; }
        }
        if (*p == '/') { p++; if (!num(&p, &step) || step < 1) goto bad; }
        if (a < lo || b > hi || a > b) {
            snprintf(perr, sizeof perr, "%s %d-%d aralığında olmalı: %s", name, lo, hi, s);
            return false;
        }
        for (int v = a; v <= b; v += step) *mask |= 1ULL << v;
        if (!*p) return true;
        if (*p++ != ',') goto bad;
    }
bad:
    snprintf(perr, sizeof perr, "geçersiz %s alanı: %s", name, s);
    return false;
}

static const char *skip_ws(const char *s) { while (*s == ' ' || *s == '\t') s++; return s; }

// s'den bir kelime al (boşluğa kadar)
static const char *word(const char *s, char *out, size_t n) {
    s = skip_ws(s);
    size_t i = 0;
    while (*s && *s != ' ' && *s != '\t') { if (i < n - 1) out[i++] = *s; s++; }
    out[i] = '\0';
    return s;
}

// "zaman komut" satırını ayrıştırır; need_cmd: komut zorunlu mu
static bool parse(const char *line, struct gorev *o, bool need_cmd) {
    memset(o, 0, sizeof *o);
    snprintf(o->line, sizeof o->line, "%s", line);
    const char *p = o->line;
    char w[64];
    p = word(p, w, sizeof w);
    if (!strcmp(w, "@acilis") || !strcmp(w, "@açılış")) {
        o->kind = ACILIS;
    } else if (!strcmp(w, "@her")) {
        o->kind = HER;
        p = word(p, w, sizeof w);
        const char *q = w;
        int n;
        if (!num(&q, &n) || n < 1) { snprintf(perr, sizeof perr, "@her için süre gerekli: @her 5dk"); return false; }
        uint64_t unit = !strcmp(q, "sn") ? 1000 : !strcmp(q, "dk") ? 60000 : !strcmp(q, "sa") ? 3600000
                      : !strcmp(q, "gun") || !strcmp(q, "gün") ? 86400000 : 0;
        if (!unit) { snprintf(perr, sizeof perr, "süre birimi sn, dk, sa ya da gun olmalı: %s", w); return false; }
        o->period_ms = (uint64_t)n * unit;
    } else {
        o->kind = CRON;
        static const char *names[5] = { "dakika", "saat", "gün", "ay", "haftanın günü" };
        static const int lo[5] = { 0, 0, 1, 1, 0 }, hi[5] = { 59, 23, 31, 12, 7 };
        uint64_t *m[5] = { &o->min, &o->hour, &o->dom, &o->mon, &o->dow };
        bool star[5];
        for (int i = 0; i < 5; i++) {
            if (i) p = word(p, w, sizeof w);
            if (!w[0]) { snprintf(perr, sizeof perr, "5 zaman alanı gerekli (dakika saat gün ay haftanın-günü)"); return false; }
            if (!field(w, lo[i], hi[i], m[i], &star[i], names[i])) return false;
        }
        if (o->dow & (1ULL << 7)) o->dow |= 1;          // 7 = pazar
        o->dom_star = star[2];
        o->dow_star = star[4];
    }
    o->cmd = skip_ws(p);
    if (need_cmd && !*o->cmd) { snprintf(perr, sizeof perr, "komut eksik"); return false; }
    return true;
}

static bool cron_match(const struct gorev *o, uint64_t secs) {
    struct anka_time t;
    unix_to_time(secs, &t);
    if (!(o->min >> t.minute & 1) || !(o->hour >> t.hour & 1) || !(o->mon >> t.month & 1)) return false;
    bool dom = o->dom >> t.day & 1, dow = o->dow >> weekday(secs) & 1;
    // cron kuralı: gün ve hafta günü ikisi de kısıtlıysa biri yeter
    if (!o->dom_star && !o->dow_star) return dom || dow;
    return dom && dow;
}

// after'dan sonraki ilk eşleşen dakika (5 yıl içinde yoksa 0)
static uint64_t cron_next(const struct gorev *o, uint64_t after) {
    uint64_t t = (after / 60 + 1) * 60;
    for (uint64_t day = t / 86400; day < t / 86400 + 5 * 366; day++) {
        uint64_t d0 = day * 86400;
        struct anka_time dt;
        unix_to_time(d0, &dt);
        if (!(o->mon >> dt.month & 1)) continue;
        bool dom = o->dom >> dt.day & 1, dow = o->dow >> weekday(d0) & 1;
        if (!o->dom_star && !o->dow_star ? !(dom || dow) : !(dom && dow)) continue;
        for (int h = 0; h < 24; h++) {
            if (!(o->hour >> h & 1)) continue;
            for (int mi = 0; mi < 60; mi++) {
                uint64_t s = d0 + (uint64_t)h * 3600 + (uint64_t)mi * 60;
                if (s >= t && o->min >> mi & 1) return s;
            }
        }
    }
    return 0;
}

// ---- görev dosyası ----------------------------------------------------------------------
static char filebuf[8192];

static void load(void) {
    ng = 0;
    long n = file_read(GOREVLER, filebuf, sizeof filebuf - 1);
    if (n <= 0) return;
    filebuf[n] = '\0';
    for (char *l = filebuf; *l && ng < MAXG; ) {
        char *e = strchr(l, '\n');
        char *next = e ? e + 1 : l + strlen(l);
        if (e) *e = '\0';
        if (e > l && e[-1] == '\r') e[-1] = '\0';
        const char *s = skip_ws(l);
        if (*s && *s != '#' && parse(s, &g[ng], true)) ng++;
        l = next;
    }
}

static void save(void) {
    static char b[8192];
    size_t n = (size_t)snprintf(b, sizeof b, "# zamanla görevleri: zaman komut (bkz. zamanla)\n");
    for (int i = 0; i < ng && n < sizeof b; i++) n += (size_t)snprintf(b + n, sizeof b - n, "%s\n", g[i].line);
    file_write(GOREVLER, b, n < sizeof b ? n : sizeof b, false);
}

static long service_pid(void) {
    static struct anka_task t[64];
    long n = ps(t, 64);
    for (long i = 0; i < n; i++)
        if (!strcmp(t[i].name, "zamanla") && (long)t[i].id != getpid() && t[i].state != 3) return (long)t[i].id;
    return 0;
}

// ---- servis --------------------------------------------------------------------------------
#define MAXCOCUK 16
static long cocuk[MAXCOCUK];

static void reap(void) {
    for (int i = 0; i < MAXCOCUK; i++)
        if (cocuk[i] > 0 && wait_pid(cocuk[i], false) != E_CALISIYOR) cocuk[i] = 0;
}

// Günlük büyüyünce son yarısını tut
static void trim_log(void) {
    struct anka_stat st;
    if (stat(GUNLUK, &st) < 0 || st.size <= GUNLUK_MAX) return;
    char *b = malloc(st.size + 1);
    if (!b) return;
    long n = file_read(GUNLUK, b, st.size);
    if (n > 0) {
        char *keep = b + n - GUNLUK_MAX / 2;
        char *nl = strchr(keep, '\n');
        if (nl) keep = nl + 1;
        file_write(GUNLUK, keep, (size_t)(b + n - keep), false);
    }
    free(b);
}

// Komutu "kabuk -c" ile çalıştırır; çıktısı ve hataları 'yaz -a' ile günlüğe
static void run(const struct gorev *o) {
    reap();
    trim_log();
    char head[320], when[48];
    fmt_time(now_secs(), when, sizeof when);
    int hn = snprintf(head, sizeof head, "[%s] %s\n", when, o->cmd);
    file_write(GUNLUK, head, (size_t)hn, true);
    int slot = -1;
    for (int i = 0; i < MAXCOCUK; i++) if (!cocuk[i]) { slot = i; break; }
    if (slot < 0) { file_write(GUNLUK, "  (çok fazla görev aynı anda çalışıyor: atlandı)\n", 52, true); return; }
    int p[2];
    if (pipe(p) < 0) return;
    char *ya[] = { "yaz", GUNLUK, "-a" };
    long ypid = spawn_io("/bin/yaz", ya, 3, p[0], -1);
    close(p[0]);
    if (ypid < 0) { close(p[1]); return; }
    char *ka[] = { "kabuk", "-c", (char *)o->cmd };
    int prev = set_stderr(-2);                          // çocukların hataları da çıktıyla birlikte günlüğe
    long kpid = spawn_io("/bin/kabuk", ka, 3, -1, p[1]);
    set_stderr(prev);
    close(p[1]);                                        // yaz, kabuk bitince EOF görür
    if (kpid > 0) cocuk[slot] = kpid;
    for (int i = 0; i < MAXCOCUK; i++) if (!cocuk[i]) { cocuk[i] = ypid; break; }
}

static int service(void) {
    if (service_pid()) return 0;                        // zaten çalışıyor
    struct anka_stat st;
    uint64_t mtime = stat(GOREVLER, &st) == 0 ? st.mtime + st.size : 0;
    load();
    uint64_t t0 = uptime_ms();
    for (int i = 0; i < ng; i++) {
        if (g[i].kind == ACILIS) run(&g[i]);
        if (g[i].kind == HER) g[i].next_ms = t0 + g[i].period_ms;
    }
    uint64_t last_min = now_secs() / 60;
    for (;;) {
        sleep_ms(1000);
        reap();
        // Dosya değiştiyse yeniden oku (aralıklı görevlerin sayacı aynı satır için korunur)
        uint64_t m = stat(GOREVLER, &st) == 0 ? st.mtime + st.size : 0;
        if (m != mtime) {
            mtime = m;
            static struct gorev old[MAXG];
            int nold = ng;
            memcpy(old, g, sizeof g);
            load();
            uint64_t now = uptime_ms();
            for (int i = 0; i < ng; i++) {
                if (g[i].kind != HER) continue;
                g[i].next_ms = now + g[i].period_ms;
                for (int k = 0; k < nold; k++)
                    if (old[k].kind == HER && !strcmp(old[k].line, g[i].line)) g[i].next_ms = old[k].next_ms;
            }
        }
        uint64_t now = uptime_ms();
        for (int i = 0; i < ng; i++)
            if (g[i].kind == HER && now >= g[i].next_ms) {
                run(&g[i]);
                while (g[i].next_ms <= now) g[i].next_ms += g[i].period_ms;
            }
        // Yeni dakika(lar): araya en fazla 5 dakika girdiyse kaçanları da çalıştır (saat ileri alınırsa atla)
        uint64_t cur = now_secs() / 60;
        if (cur != last_min) {
            uint64_t from = cur > last_min && cur - last_min <= 5 ? last_min + 1 : cur;
            for (uint64_t mi = from; mi <= cur; mi++)
                for (int i = 0; i < ng; i++)
                    if (g[i].kind == CRON && cron_match(&g[i], mi * 60)) run(&g[i]);
            last_min = cur;
        }
    }
}

// ---- komut satırı ----------------------------------------------------------------------
static void join(char *out, size_t n, int argc, char **argv) {
    size_t w = 0;
    out[0] = '\0';
    for (int i = 0; i < argc && w < n; i++) w += (size_t)snprintf(out + w, n - w, "%s%s", i ? " " : "", argv[i]);
}

static void describe(const struct gorev *o, uint64_t now) {
    char b[48];
    if (o->kind == ACILIS) printf("her açılışta");
    else if (o->kind == HER) {
        uint64_t s = o->period_ms / 1000;
        if (s % 86400 == 0) printf("her %lu günde", s / 86400);
        else if (s % 3600 == 0) printf("her %lu saatte", s / 3600);
        else if (s % 60 == 0) printf("her %lu dakikada", s / 60);
        else printf("her %lu saniyede", s);
    } else {
        uint64_t nx = cron_next(o, now);
        if (nx) { fmt_time(nx, b, sizeof b); printf("sonraki: %s", b); }
        else printf("hiç çalışmaz (tarih yok)");
    }
}

static int list(void) {
    load();
    long pid = service_pid();
    if (pid) { set_color(RENK_YESIL); printf("Servis çalışıyor (görev #%ld)\n", pid); }
    else { set_color(RENK_SARI); printf("Servis çalışmıyor (başlatmak için: zamanla -d &)\n"); }
    set_color(RENK_NORMAL);
    if (!ng) { printf("Görev yok. Örnek: zamanla ekle \"*/10 * * * *\" echo merhaba\n"); return 0; }
    uint64_t now = now_secs();
    for (int i = 0; i < ng; i++) {
        set_color(RENK_TURUNCU); printf("%2d  ", i + 1);
        set_color(RENK_NORMAL);  printf("%s\n    ", g[i].line);
        set_color(RENK_SOLUK);   describe(&g[i], now); printf("\n");
        set_color(RENK_NORMAL);
    }
    return 0;
}

static int add(int argc, char **argv) {
    // Zaman tırnaklı tek argüman ("*/5 * * * *") ya da ayrı ayrı yazılmış olabilir: birleştir, öyle ayrıştır
    char line[256];
    join(line, sizeof line, argc, argv);
    struct gorev o;
    if (!parse(line, &o, true)) { eprintf("zamanla: %s\n", perr); return 2; }
    load();
    if (ng >= MAXG) { eprintf("zamanla: en fazla %d görev\n", MAXG); return 1; }
    g[ng++] = o;
    snprintf(g[ng - 1].line, sizeof g[0].line, "%s", line);
    save();
    printf("%d. görev eklendi: ", ng);
    describe(&o, now_secs());
    printf("\n");
    if (!service_pid()) { set_color(RENK_SARI); printf("Not: servis çalışmıyor (zamanla -d &)\n"); set_color(RENK_NORMAL); }
    return 0;
}

static int del(const char *s) {
    load();
    int k = atoi(s);
    if (k < 1 || k > ng) { eprintf("zamanla: %s numaralı görev yok (liste: zamanla)\n", s); return 1; }
    printf("Silindi: %s\n", g[k - 1].line);
    for (int i = k - 1; i < ng - 1; i++) g[i] = g[i + 1];
    ng--;
    save();
    return 0;
}

static int log_tail(int lines) {
    struct anka_stat st;
    if (stat(GUNLUK, &st) < 0) { printf("Günlük boş\n"); return 0; }
    char *b = malloc(st.size + 1);
    if (!b) return 1;
    long n = file_read(GUNLUK, b, st.size);
    if (n < 0) n = 0;
    b[n] = '\0';
    char *p = b + n;
    for (int c = 0; p > b; p--) if (p[-1] == '\n' && ++c > lines) break;
    printf("%s", p);
    free(b);
    return 0;
}

// "YYYY-AA-GG SS:DD" -> saniye
static bool parse_date(const char *s, uint64_t *out) {
    int y, mo, d, h = 0, mi = 0;
    const char *p = s;
    if (!num(&p, &y) || *p++ != '-' || !num(&p, &mo) || *p++ != '-' || !num(&p, &d)) return false;
    p = skip_ws(p);
    if (*p && (!num(&p, &h) || *p++ != ':' || !num(&p, &mi))) return false;
    if (mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59) return false;
    *out = (uint64_t)days_from_civil(y, (unsigned)mo, (unsigned)d) * 86400 + (uint64_t)h * 3600 + (uint64_t)mi * 60;
    return true;
}

static int next_cmd(int argc, char **argv) {
    // zamanla sonraki <zaman...> [YYYY-AA-GG SS:DD]: tarih varsa sondaki bir ya da iki argüman
    uint64_t from = now_secs();
    if (argc >= 2) {
        char d[48];
        snprintf(d, sizeof d, "%s %s", argv[argc - 2], argv[argc - 1]);
        if (argc >= 3 && parse_date(d, &from)) argc -= 2;
        else if (parse_date(argv[argc - 1], &from)) argc -= 1;
        else from = now_secs();
    }
    char line[256];
    join(line, sizeof line, argc, argv);
    struct gorev o;
    if (!parse(line, &o, false)) { eprintf("zamanla: %s\n", perr); return 2; }
    if (o.kind != CRON) { eprintf("zamanla: sonraki sadece cron biçimi için (dakika saat gün ay haftanın-günü)\n"); return 2; }
    uint64_t t = from;
    for (int i = 0; i < 3; i++) {
        t = cron_next(&o, t);
        if (!t) { if (!i) printf("hiç çalışmaz (5 yıl içinde eşleşen tarih yok)\n"); break; }
        char b[48];
        fmt_time(t, b, sizeof b);
        printf("%s\n", b);
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2 || !strcmp(argv[1], "liste")) return list();
    if (!strcmp(argv[1], "-d")) return service();
    if (!strcmp(argv[1], "ekle") && argc >= 3) return add(argc - 2, argv + 2);
    if (!strcmp(argv[1], "sil") && argc == 3) return del(argv[2]);
    if (!strcmp(argv[1], "gunluk") || !strcmp(argv[1], "günlük")) return log_tail(argc > 2 ? atoi(argv[2]) : 20);
    if (!strcmp(argv[1], "sonraki") && argc >= 3) return next_cmd(argc - 2, argv + 2);
    eprintf("Kullanım: zamanla [liste] | ekle <zaman> <komut> | sil <no> | gunluk [n] | sonraki <zaman> [tarih] | -d\n"
            "Zaman: \"dk sa gün ay hgünü\" (cron: * */5 1-5 1,15), @her 10dk, @acilis\n");
    return 2;
}
