// Zamanlanmış görevler: zaman ifadesi ayrıştırma, sonraki çalışma zamanı, görev dosyası.
// Kullananlar: zamanla (servis + komut satırı), ayarlar (Zamanlanmış görevler sayfası).
#include "zamanlama.h"

char zg_hata[96];

// ---- tarih hesapları (yerel saat, saniye cinsinden "yerel Unix zamanı") ----------------
int64_t zg_gun_no(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

uint64_t zg_simdi(void) {
    struct anka_time t;
    get_time(&t);
    return (uint64_t)zg_gun_no(t.year, t.month, t.day) * 86400 + t.hour * 3600u + t.minute * 60u + t.second;
}

static int weekday(uint64_t secs) { return (int)((secs / 86400 + 4) % 7); }   // 1970-01-01 perşembe; 0 = pazar

void zg_tarih(uint64_t secs, char *b, size_t n) {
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
            snprintf(zg_hata, sizeof zg_hata, "%s %d-%d aralığında olmalı: %s", name, lo, hi, s);
            return false;
        }
        for (int v = a; v <= b; v += step) *mask |= 1ULL << v;
        if (!*p) return true;
        if (*p++ != ',') goto bad;
    }
bad:
    snprintf(zg_hata, sizeof zg_hata, "geçersiz %s alanı: %s", name, s);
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

bool zg_ayristir(const char *line, struct zgorev *o, bool need_cmd) {
    memset(o, 0, sizeof *o);
    line = skip_ws(line);
    if (strlen(line) >= sizeof o->line) { snprintf(zg_hata, sizeof zg_hata, "satır çok uzun (en fazla %d bayt)", ZG_SATIR - 1); return false; }
    snprintf(o->line, sizeof o->line, "%s", line);
    // Sondaki boşlukları at (kaydedilen satır temiz olsun)
    for (size_t n = strlen(o->line); n && (o->line[n - 1] == ' ' || o->line[n - 1] == '\t'); n--) o->line[n - 1] = '\0';
    const char *p = o->line;
    char w[64];
    p = word(p, w, sizeof w);
    if (!strcmp(w, "@acilis") || !strcmp(w, "@açılış")) {
        o->kind = ZG_ACILIS;
    } else if (!strcmp(w, "@her")) {
        o->kind = ZG_HER;
        p = word(p, w, sizeof w);
        const char *q = w;
        int n;
        if (!num(&q, &n) || n < 1) { snprintf(zg_hata, sizeof zg_hata, "@her için süre gerekli: @her 5dk"); return false; }
        uint64_t unit = !strcmp(q, "sn") ? 1000 : !strcmp(q, "dk") ? 60000 : !strcmp(q, "sa") ? 3600000
                      : !strcmp(q, "gun") || !strcmp(q, "gün") ? 86400000 : 0;
        if (!unit) { snprintf(zg_hata, sizeof zg_hata, "süre birimi sn, dk, sa ya da gun olmalı: %s", w); return false; }
        o->period_ms = (uint64_t)n * unit;
    } else if (w[0] == '@') {
        snprintf(zg_hata, sizeof zg_hata, "bilinmeyen zaman: %s (@her, @acilis)", w);
        return false;
    } else {
        o->kind = ZG_CRON;
        static const char *names[5] = { "dakika", "saat", "gün", "ay", "haftanın günü" };
        static const int lo[5] = { 0, 0, 1, 1, 0 }, hi[5] = { 59, 23, 31, 12, 7 };
        uint64_t *m[5] = { &o->min, &o->hour, &o->dom, &o->mon, &o->dow };
        bool star[5];
        for (int i = 0; i < 5; i++) {
            if (i) p = word(p, w, sizeof w);
            if (!w[0]) { snprintf(zg_hata, sizeof zg_hata, "5 zaman alanı gerekli (dakika saat gün ay haftanın-günü)"); return false; }
            if (!field(w, lo[i], hi[i], m[i], &star[i], names[i])) return false;
        }
        if (o->dow & (1ULL << 7)) o->dow |= 1;          // 7 = pazar
        o->dom_star = star[2];
        o->dow_star = star[4];
    }
    o->cmd_off = (uint16_t)(skip_ws(p) - o->line);
    if (need_cmd && !*zg_komut(o)) { snprintf(zg_hata, sizeof zg_hata, "komut eksik"); return false; }
    return true;
}

bool zg_cron_eslesir(const struct zgorev *o, uint64_t secs) {
    struct anka_time t;
    unix_to_time(secs, &t);
    if (!(o->min >> t.minute & 1) || !(o->hour >> t.hour & 1) || !(o->mon >> t.month & 1)) return false;
    bool dom = o->dom >> t.day & 1, dow = o->dow >> weekday(secs) & 1;
    // cron kuralı: gün ve hafta günü ikisi de kısıtlıysa biri yeter
    if (!o->dom_star && !o->dow_star) return dom || dow;
    return dom && dow;
}

uint64_t zg_cron_sonraki(const struct zgorev *o, uint64_t after) {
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

void zg_tarif(const struct zgorev *o, uint64_t now, char *b, size_t n) {
    if (o->kapali) { snprintf(b, n, "kapalı"); return; }
    if (o->kind == ZG_ACILIS) { snprintf(b, n, "her açılışta"); return; }
    if (o->kind == ZG_HER) {
        uint64_t s = o->period_ms / 1000;
        if (s % 86400 == 0) snprintf(b, n, "her %lu günde", s / 86400);
        else if (s % 3600 == 0) snprintf(b, n, "her %lu saatte", s / 3600);
        else if (s % 60 == 0) snprintf(b, n, "her %lu dakikada", s / 60);
        else snprintf(b, n, "her %lu saniyede", s);
        return;
    }
    uint64_t nx = zg_cron_sonraki(o, now);
    if (!nx) { snprintf(b, n, "hiç çalışmaz (tarih yok)"); return; }
    char t[40];
    zg_tarih(nx, t, sizeof t);
    snprintf(b, n, "sonraki: %s", t);
}

// ---- görev dosyası ----------------------------------------------------------------------
int zg_yukle(struct zgorev *g, int max) {
    static char buf[ZG_MAX * ZG_SATIR];
    int ng = 0;
    long n = file_read(ZG_DOSYA, buf, sizeof buf - 1);
    if (n <= 0) return 0;
    buf[n] = '\0';
    for (char *l = buf; *l && ng < max; ) {
        char *e = strchr(l, '\n');
        char *next = e ? e + 1 : l + strlen(l);
        if (e) {
            *e = '\0';
            if (e > l && e[-1] == '\r') e[-1] = '\0';
        }
        const char *s = skip_ws(l);
        bool off = s[0] == '#' && s[1] == '-';
        if (off) s += 2;
        if (*s && (off || *s != '#') && zg_ayristir(s, &g[ng], true)) g[ng++].kapali = off;
        l = next;
    }
    return ng;
}

bool zg_kaydet(const struct zgorev *g, int n) {
    static char b[ZG_MAX * (ZG_SATIR + 4) + 128];
    size_t w = (size_t)snprintf(b, sizeof b, "# zamanla görevleri: zaman komut (bkz. zamanla); \"#- \" kapalı görev\n");
    for (int i = 0; i < n && w < sizeof b; i++)
        w += (size_t)snprintf(b + w, sizeof b - w, "%s%s\n", g[i].kapali ? "#- " : "", g[i].line);
    if (w > sizeof b) w = sizeof b;
    if (file_write(ZG_DOSYA, b, w, false) < 0) { snprintf(zg_hata, sizeof zg_hata, "%s yazılamadı", ZG_DOSYA); return false; }
    return true;
}

long zg_servis_pid(void) {
    static struct anka_task t[64];
    long n = ps(t, 64);
    for (long i = 0; i < n; i++)
        if (!strcmp(t[i].name, "zamanla") && (long)t[i].id != getpid() && t[i].state != 3) return (long)t[i].id;
    return 0;
}
