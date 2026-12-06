// zamanla: komutları belirli zamanlarda çalıştırır (cron benzeri).
//
//   zamanla                         görevler, sonraki çalışma zamanları ve servisin durumu
//   zamanla ekle <zaman> <komut>    görev ekle (komut kabukla çalışır: boru, ;, $( ) olabilir)
//   zamanla sil <no>                görevi sil
//   zamanla kapat|ac <no>           görevi silmeden durdur / yeniden aç
//   zamanla gunluk [satır]          son çıktılar (/sistem/zamanla.log)
//   zamanla sonraki <zaman> [YYYY-AA-GG SS:DD]   ifadenin sonraki 3 çalışma zamanı (denemek için)
//   zamanla -d                      servis (açılışta kernel başlatır)
//
// Zaman biçimleri:
//   dakika saat gün ay haftanın-günü   cron gibi: *  5  1-5  */15  0-30/10  1,15  (hafta günü 0/7 pazar, 1 pazartesi)
//   @her <n>sn|dk|sa|gun                 aralıkla (servis başladıktan n süre sonra ilk kez)
//   @acilis                              her açılışta bir kez
// Görevler /sistem/zamanla.txt dosyasında (satır başına "zaman komut"; # yorum, "#- " kapalı görev).
// Ayrıştırma ve dosya işleri user/lib/zamanlama.c'de (Ayarlar da kullanır). Servis dosyayı her
// saniye denetler, değişince yeniden okur. Her çalıştırma günlüğe tarih ve komutla yazılır;
// komutun çıktısı ve hataları da günlüğe gider.
#include "zamanlama.h"

static struct zgorev g[ZG_MAX];
static int ng;

static void load(void) { ng = zg_yukle(g, ZG_MAX); }

// Servis sadece açık görevlerle çalışır
static void load_active(void) {
    load();
    int k = 0;
    for (int i = 0; i < ng; i++) if (!g[i].kapali) g[k++] = g[i];
    ng = k;
}
static bool save(void) {
    if (zg_kaydet(g, ng)) return true;
    eprintf("zamanla: %s\n", zg_hata);
    return false;
}

// ---- servis --------------------------------------------------------------------------------
#define ZG_GUNLUK_MAX 32768
#define MAXCOCUK 16
static long cocuk[MAXCOCUK];

static void reap(void) {
    for (int i = 0; i < MAXCOCUK; i++)
        if (cocuk[i] > 0 && wait_pid(cocuk[i], false) != E_CALISIYOR) cocuk[i] = 0;
}

// Günlük büyüyünce son yarısını tut
static void trim_log(void) {
    struct anka_stat st;
    if (stat(ZG_GUNLUK, &st) < 0 || st.size <= ZG_GUNLUK_MAX) return;
    char *b = malloc(st.size + 1);
    if (!b) return;
    long n = file_read(ZG_GUNLUK, b, st.size);
    if (n > 0) {
        char *keep = b + n - ZG_GUNLUK_MAX / 2;
        char *nl = strchr(keep, '\n');
        if (nl) keep = nl + 1;
        file_write(ZG_GUNLUK, keep, (size_t)(b + n - keep), false);
    }
    free(b);
}

// Komutu "kabuk -c" ile çalıştırır; çıktısı ve hataları 'yaz -a' ile günlüğe
static void run(const struct zgorev *o) {
    reap();
    trim_log();
    char head[320], when[48];
    zg_tarih(zg_simdi(), when, sizeof when);
    int hn = snprintf(head, sizeof head, "[%s] %s\n", when, zg_komut(o));
    file_write(ZG_GUNLUK, head, (size_t)hn, true);
    int slot = -1;
    for (int i = 0; i < MAXCOCUK; i++) if (!cocuk[i]) { slot = i; break; }
    if (slot < 0) { file_write(ZG_GUNLUK, "  (çok fazla görev aynı anda çalışıyor: atlandı)\n", 52, true); return; }
    int p[2];
    if (pipe(p) < 0) return;
    char *ya[] = { "yaz", ZG_GUNLUK, "-a" };
    long ypid = spawn_io("/bin/yaz", ya, 3, p[0], -1);
    close(p[0]);
    if (ypid < 0) { close(p[1]); return; }
    char *ka[] = { "kabuk", "-c", (char *)zg_komut(o) };
    int prev = set_stderr(-2);                          // çocukların hataları da çıktıyla birlikte günlüğe
    long kpid = spawn_io("/bin/kabuk", ka, 3, -1, p[1]);
    set_stderr(prev);
    close(p[1]);                                        // yaz, kabuk bitince EOF görür
    if (kpid > 0) cocuk[slot] = kpid;
    for (int i = 0; i < MAXCOCUK; i++) if (!cocuk[i]) { cocuk[i] = ypid; break; }
}

static int service(void) {
    if (zg_servis_pid()) return 0;                        // zaten çalışıyor
    struct anka_stat st;
    uint64_t mtime = stat(ZG_DOSYA, &st) == 0 ? st.mtime + st.size : 0;
    load_active();
    uint64_t t0 = uptime_ms();
    for (int i = 0; i < ng; i++) {
        if (g[i].kind == ZG_ACILIS) run(&g[i]);
        if (g[i].kind == ZG_HER) g[i].next_ms = t0 + g[i].period_ms;
    }
    uint64_t last_min = zg_simdi() / 60;
    for (;;) {
        sleep_ms(1000);
        reap();
        // Dosya değiştiyse yeniden oku (aralıklı görevlerin sayacı aynı satır için korunur)
        uint64_t m = stat(ZG_DOSYA, &st) == 0 ? st.mtime + st.size : 0;
        if (m != mtime) {
            mtime = m;
            static struct zgorev old[ZG_MAX];
            int nold = ng;
            memcpy(old, g, sizeof g);
            load_active();
            uint64_t now = uptime_ms();
            for (int i = 0; i < ng; i++) {
                if (g[i].kind != ZG_HER) continue;
                g[i].next_ms = now + g[i].period_ms;
                for (int k = 0; k < nold; k++)
                    if (old[k].kind == ZG_HER && !strcmp(old[k].line, g[i].line)) g[i].next_ms = old[k].next_ms;
            }
        }
        uint64_t now = uptime_ms();
        for (int i = 0; i < ng; i++)
            if (g[i].kind == ZG_HER && now >= g[i].next_ms) {
                run(&g[i]);
                while (g[i].next_ms <= now) g[i].next_ms += g[i].period_ms;
            }
        // Yeni dakika(lar): araya en fazla 5 dakika girdiyse kaçanları da çalıştır (saat ileri alınırsa atla)
        uint64_t cur = zg_simdi() / 60;
        if (cur != last_min) {
            uint64_t from = cur > last_min && cur - last_min <= 5 ? last_min + 1 : cur;
            for (uint64_t mi = from; mi <= cur; mi++)
                for (int i = 0; i < ng; i++)
                    if (g[i].kind == ZG_CRON && zg_cron_eslesir(&g[i], mi * 60)) run(&g[i]);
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

static void describe(const struct zgorev *o, uint64_t now) {
    char b[64];
    zg_tarif(o, now, b, sizeof b);
    printf("%s", b);
}

static int list(void) {
    load();
    long pid = zg_servis_pid();
    if (pid) { set_color(RENK_YESIL); printf("Servis çalışıyor (görev #%ld)\n", pid); }
    else { set_color(RENK_SARI); printf("Servis çalışmıyor (başlatmak için: zamanla -d &)\n"); }
    set_color(RENK_NORMAL);
    if (!ng) { printf("Görev yok. Örnek: zamanla ekle \"*/10 * * * *\" echo merhaba\n"); return 0; }
    uint64_t now = zg_simdi();
    for (int i = 0; i < ng; i++) {
        set_color(RENK_TURUNCU); printf("%2d  ", i + 1);
        set_color(g[i].kapali ? RENK_SOLUK : RENK_NORMAL);  printf("%s\n    ", g[i].line);
        set_color(RENK_SOLUK);   describe(&g[i], now); printf("\n");
        set_color(RENK_NORMAL);
    }
    return 0;
}

static int add(int argc, char **argv) {
    // Zaman tırnaklı tek argüman ("*/5 * * * *") ya da ayrı ayrı yazılmış olabilir: birleştir, öyle ayrıştır
    char line[256];
    join(line, sizeof line, argc, argv);
    struct zgorev o;
    if (!zg_ayristir(line, &o, true)) { eprintf("zamanla: %s\n", zg_hata); return 2; }
    load();
    if (ng >= ZG_MAX) { eprintf("zamanla: en fazla %d görev\n", ZG_MAX); return 1; }
    g[ng++] = o;
    if (!save()) return 1;
    printf("%d. görev eklendi: ", ng);
    describe(&o, zg_simdi());
    printf("\n");
    if (!zg_servis_pid()) { set_color(RENK_SARI); printf("Not: servis çalışmıyor (zamanla -d &)\n"); set_color(RENK_NORMAL); }
    return 0;
}

static int del(const char *s) {
    load();
    int k = atoi(s);
    if (k < 1 || k > ng) { eprintf("zamanla: %s numaralı görev yok (liste: zamanla)\n", s); return 1; }
    printf("Silindi: %s\n", g[k - 1].line);
    for (int i = k - 1; i < ng - 1; i++) g[i] = g[i + 1];
    ng--;
    return save() ? 0 : 1;
}

static int toggle(const char *s, bool off) {
    load();
    int k = atoi(s);
    if (k < 1 || k > ng) { eprintf("zamanla: %s numaralı görev yok (liste: zamanla)\n", s); return 1; }
    g[k - 1].kapali = off;
    if (!save()) return 1;
    printf("%s: %s\n", off ? "Kapatıldı" : "Açıldı", g[k - 1].line);
    return 0;
}

static int log_tail(int lines) {
    struct anka_stat st;
    if (stat(ZG_GUNLUK, &st) < 0) { printf("Günlük boş\n"); return 0; }
    char *b = malloc(st.size + 1);
    if (!b) return 1;
    long n = file_read(ZG_GUNLUK, b, st.size);
    if (n < 0) n = 0;
    b[n] = '\0';
    char *p = b + n;
    for (int c = 0; p > b; p--) if (p[-1] == '\n' && ++c > lines) break;
    printf("%s", p);
    free(b);
    return 0;
}

static bool num(const char **p, int *v) {
    if (**p < '0' || **p > '9') return false;
    *v = 0;
    while (**p >= '0' && **p <= '9') *v = *v * 10 + (*(*p)++ - '0');
    return true;
}

// "YYYY-AA-GG SS:DD" -> saniye
static bool tarih_oku(const char *s, uint64_t *out) {
    int y, mo, d, h = 0, mi = 0;
    const char *p = s;
    if (!num(&p, &y) || *p++ != '-' || !num(&p, &mo) || *p++ != '-' || !num(&p, &d)) return false;
    while (*p == ' ') p++;
    if (*p && (!num(&p, &h) || *p++ != ':' || !num(&p, &mi))) return false;
    if (mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59) return false;
    *out = (uint64_t)zg_gun_no(y, (unsigned)mo, (unsigned)d) * 86400 + (uint64_t)h * 3600 + (uint64_t)mi * 60;
    return true;
}

static int next_cmd(int argc, char **argv) {
    // zamanla sonraki <zaman...> [YYYY-AA-GG SS:DD]: tarih varsa sondaki bir ya da iki argüman
    uint64_t from = zg_simdi();
    if (argc >= 2) {
        char d[48];
        snprintf(d, sizeof d, "%s %s", argv[argc - 2], argv[argc - 1]);
        if (argc >= 3 && tarih_oku(d, &from)) argc -= 2;
        else if (tarih_oku(argv[argc - 1], &from)) argc -= 1;
        else from = zg_simdi();
    }
    char line[256];
    join(line, sizeof line, argc, argv);
    struct zgorev o;
    if (!zg_ayristir(line, &o, false)) { eprintf("zamanla: %s\n", zg_hata); return 2; }
    if (o.kind != ZG_CRON) { eprintf("zamanla: sonraki sadece cron biçimi için (dakika saat gün ay haftanın-günü)\n"); return 2; }
    uint64_t t = from;
    for (int i = 0; i < 3; i++) {
        t = zg_cron_sonraki(&o, t);
        if (!t) { if (!i) printf("hiç çalışmaz (5 yıl içinde eşleşen tarih yok)\n"); break; }
        char b[48];
        zg_tarih(t, b, sizeof b);
        printf("%s\n", b);
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2 || !strcmp(argv[1], "liste")) return list();
    if (!strcmp(argv[1], "-d")) return service();
    if (!strcmp(argv[1], "ekle") && argc >= 3) return add(argc - 2, argv + 2);
    if (!strcmp(argv[1], "sil") && argc == 3) return del(argv[2]);
    if (!strcmp(argv[1], "kapat") && argc == 3) return toggle(argv[2], true);
    if ((!strcmp(argv[1], "ac") || !strcmp(argv[1], "aç")) && argc == 3) return toggle(argv[2], false);
    if (!strcmp(argv[1], "gunluk") || !strcmp(argv[1], "günlük")) return log_tail(argc > 2 ? atoi(argv[2]) : 20);
    if (!strcmp(argv[1], "sonraki") && argc >= 3) return next_cmd(argc - 2, argv + 2);
    eprintf("Kullanım: zamanla [liste] | ekle <zaman> <komut> | sil <no> | kapat|ac <no> | gunluk [n] | sonraki <zaman> [tarih] | -d\n"
            "Zaman: \"dk sa gün ay hgünü\" (cron: * */5 1-5 1,15), @her 10dk, @acilis\n");
    return 2;
}
