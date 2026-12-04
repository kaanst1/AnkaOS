// kur: ağdan program kurar (paket yöneticisi).
//   kur liste              paket dizinini göster
//   kur <ad> [ad...]       kur ya da güncelle (/programlar/<ad>; kabuk orada da arar, diske kaydedilir)
//   kur guncelle           kurulu paketlerin yeni sürümlerini kur
//   kur sil <ad>           kaldır (sadece kur ile kurulanlar)
//   kur kaynak [adres]     paket kaynağını göster/değiştir ("varsayilan": GitHub)
// Kaynak: <adres>/dizin.txt satırları "ad|sürüm|boyut|sha256|açıklama"; program <adres>/<ad>.
// İndirilen dosyanın boyutu, SHA-256 özeti ve ELF başlığı doğrulanmadan diske yazılmaz.
// /bin'deki sistem programlarıyla aynı adda paket kurulmaz (her açılışta initrd'den gelirler).
#include "anka.h"

#define VARSAYILAN "https://raw.githubusercontent.com/kaanst1/AnkaOS/main/paketler/"
#define KAYNAK_DOSYASI "/sistem/paket_kaynagi.txt"
#define KURULU_DOSYASI "/sistem/kurulu.txt"
#define MAXPKG 64
#define HEDEF "/programlar"

struct pkg { char name[32], ver[16], sha[65], desc[128]; long size; };
static struct pkg idx[MAXPKG];
static int nidx;
static struct { char name[32], ver[16]; } inst[MAXPKG];
static int ninst;
static char source[256];

// ---- yardımcılar ----------------------------------------------------------------------

static bool valid_name(const char *s) {
    if (!*s || strlen(s) >= 32) return false;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '_' || *s == '-')) return false;
    return true;
}

// s içindeki '|' ile ayrılmış alanları böler (yerinde)
static int split(char *s, char **f, int max) {
    int n = 0;
    f[n++] = s;
    for (; *s && n < max; s++) if (*s == '|') { *s = 0; f[n++] = s + 1; }
    return n;
}

static void copy(char *dst, const char *src, size_t n) { snprintf(dst, n, "%s", src); }

// Satır satır gez: cb her satır için (sondaki \r atılmış, yorum ve boşlar hariç)
static void each_line(char *buf, void (*cb)(char *line)) {
    for (char *l = buf; *l; ) {
        char *e = l;
        while (*e && *e != '\n') e++;
        char *next = *e ? e + 1 : e;
        *e = 0;
        if (e > l && e[-1] == '\r') e[-1] = 0;
        if (*l && *l != '#') cb(l);
        l = next;
    }
}

static void load_source(void) {
    char b[256] = { 0 };
    long n = file_read(KAYNAK_DOSYASI, b, sizeof b - 1);
    if (n > 0) {
        b[n] = 0;
        char *e = b;
        while (*e && *e != '\n' && *e != '\r') e++;
        *e = 0;
    }
    copy(source, n > 0 && b[0] ? b : VARSAYILAN, sizeof source - 1);
    size_t l = strlen(source);
    if (l && source[l - 1] != '/') { source[l] = '/'; source[l + 1] = 0; }
}

static void inst_line(char *l) {
    char *f[2];
    if (split(l, f, 2) == 2 && ninst < MAXPKG) { copy(inst[ninst].name, f[0], 32); copy(inst[ninst].ver, f[1], 16); ninst++; }
}

static void load_installed(void) {
    static char b[4096];
    long n = file_read(KURULU_DOSYASI, b, sizeof b - 1);
    ninst = 0;
    if (n <= 0) return;
    b[n] = 0;
    each_line(b, inst_line);
}

static void save_installed(void) {
    char b[4096];
    size_t n = (size_t)snprintf(b, sizeof b, "# kur ile kurulan paketler: ad|sürüm\n");
    for (int i = 0; i < ninst && n < sizeof b; i++) n += (size_t)snprintf(b + n, sizeof b - n, "%s|%s\n", inst[i].name, inst[i].ver);
    file_write(KURULU_DOSYASI, b, n, false);
}

static int find_installed(const char *name) {
    for (int i = 0; i < ninst; i++) if (!strcmp(inst[i].name, name)) return i;
    return -1;
}

static void idx_line(char *l) {
    char *f[5];
    if (split(l, f, 5) != 5 || nidx >= MAXPKG || !valid_name(f[0]) || strlen(f[3]) != 64) return;
    struct pkg *p = &idx[nidx++];
    copy(p->name, f[0], sizeof p->name);
    copy(p->ver, f[1], sizeof p->ver);
    p->size = (long)atoi(f[2]);
    copy(p->sha, f[3], sizeof p->sha);
    copy(p->desc, f[4], sizeof p->desc);
}

static bool fetch_index(void) {
    char url[300];
    snprintf(url, sizeof url, "%sdizin.txt", source);
    struct http_response r;
    if (http_get(url, &r, false) < 0) { eprintf("kur: paket dizini alınamadı: %s\n", http_error()); http_free(&r); return false; }
    if (r.status != 200) { eprintf("kur: paket dizini alınamadı (%s)\n", r.status_line); http_free(&r); return false; }
    r.body[r.len] = 0;
    nidx = 0;
    each_line(r.body, idx_line);
    http_free(&r);
    if (!nidx) { eprintf("kur: paket dizini boş ya da bozuk (%s)\n", url); return false; }
    return true;
}

static struct pkg *find_pkg(const char *name) {
    for (int i = 0; i < nidx; i++) if (!strcmp(idx[i].name, name)) return &idx[i];
    return NULL;
}

// ---- komutlar ---------------------------------------------------------------------------

static int list(void) {
    if (!fetch_index()) return 1;
    set_color(RENK_SOLUK); printf("Kaynak: %s\n", source); set_color(RENK_NORMAL);
    for (int i = 0; i < nidx; i++) {
        struct pkg *p = &idx[i];
        int k = find_installed(p->name);
        set_color(RENK_TURUNCU); printf("  %-10s", p->name);
        set_color(RENK_NORMAL);  printf(" %-5s %3ld KiB  ", p->ver, (p->size + 1023) / 1024);
        if (k < 0) { set_color(RENK_SOLUK); printf("%-12s", "-"); }
        else if (strcmp(inst[k].ver, p->ver)) { set_color(RENK_SARI); printf("%-12s", "güncellenebilir"); }
        else { set_color(RENK_YESIL); printf("%-12s", "kurulu"); }
        set_color(RENK_SOLUK); printf(" %s\n", p->desc);
        set_color(RENK_NORMAL);
    }
    printf("Kurmak için: kur <ad>\n");
    return 0;
}

static bool install(const char *name, bool quiet_if_same) {
    if (!valid_name(name)) { eprintf("kur: geçersiz paket adı: %s\n", name); return false; }
    struct pkg *p = find_pkg(name);
    if (!p) { eprintf("kur: '%s' diye bir paket yok (liste: kur liste)\n", name); return false; }
    int k = find_installed(name);
    char path[64], sys[64];
    snprintf(path, sizeof path, HEDEF "/%s", name);
    snprintf(sys, sizeof sys, "/bin/%s", name);
    struct anka_stat st;
    if (stat(sys, &st) == 0) { eprintf("kur: %s bir sistem programı, aynı adda paket kurulmaz\n", sys); return false; }
    if (k >= 0 && !strcmp(inst[k].ver, p->ver)) {
        if (!quiet_if_same) printf("%s %s zaten kurulu\n", name, p->ver);
        return true;
    }
    char url[300];
    snprintf(url, sizeof url, "%s%s", source, name);
    printf("%s %s indiriliyor (%ld KiB)...\n", name, p->ver, (p->size + 1023) / 1024);
    struct http_response r;
    if (http_get(url, &r, false) < 0) { eprintf("kur: indirilemedi: %s\n", http_error()); http_free(&r); return false; }
    bool ok = false;
    char sha[65];
    if (r.status != 200) eprintf("kur: indirilemedi (%s)\n", r.status_line);
    else if ((long)r.len != p->size) eprintf("kur: boyut tutmuyor (%lu bayt, beklenen %ld): kurulmadı\n", r.len, p->size);
    else if (sha256_hex(r.body, r.len, sha), strcmp(sha, p->sha)) eprintf("kur: SHA-256 özeti tutmuyor: dosya bozuk ya da değiştirilmiş, kurulmadı\n");
    else if (r.len < 4 || memcmp(r.body, "\x7f" "ELF", 4)) eprintf("kur: indirilen dosya bir program değil: kurulmadı\n");
    else if (mkdir(HEDEF, false), file_write(path, r.body, r.len, false) < 0) eprintf("kur: %s yazılamadı\n", path);
    else ok = true;
    if (ok) {
        if (k < 0) { k = ninst++; copy(inst[k].name, name, 32); }
        copy(inst[k].ver, p->ver, 16);
        save_installed();
        set_color(RENK_YESIL); printf("%s %s kuruldu", name, p->ver); set_color(RENK_SOLUK);
        printf(" (SHA-256 doğrulandı, %lu ms) -> %s\n", r.ms, path); set_color(RENK_NORMAL);
    }
    http_free(&r);
    return ok;
}

static int remove_pkg(const char *name) {
    int k = find_installed(name);
    if (k < 0) {
        char path[64];
        struct anka_stat st;
        snprintf(path, sizeof path, "/bin/%s", name);
        if (valid_name(name) && stat(path, &st) == 0) eprintf("kur: %s bir sistem programı, kaldırılamaz\n", name);
        else eprintf("kur: %s kurulu değil\n", name);
        return 1;
    }
    char path[64];
    snprintf(path, sizeof path, HEDEF "/%s", name);
    unlink(path, false);
    inst[k] = inst[--ninst];
    save_installed();
    printf("%s kaldırıldı\n", name);
    return 0;
}

static int set_source(const char *url) {
    if (!strcmp(url, "varsayilan")) {
        unlink(KAYNAK_DOSYASI, false);
        load_source();
    } else {
        if (strncmp(url, "https://", 8) && strncmp(url, "http://", 7)) { eprintf("kur: adres http:// ya da https:// ile başlamalı\n"); return 1; }
        char b[260];
        int n = snprintf(b, sizeof b, "%s\n", url);
        file_write(KAYNAK_DOSYASI, b, (size_t)n, false);
        load_source();
    }
    printf("Paket kaynağı: %s\n", source);
    if (!strncmp(source, "http://", 7)) {
        set_color(RENK_SARI);
        printf("Uyarı: şifresiz kaynak. Dosyalar dizindeki SHA-256'ya göre doğrulanır ama dizin de aynı yoldan geliyor.\n");
        set_color(RENK_NORMAL);
    }
    return 0;
}

int main(int argc, char **argv) {
    load_source();
    load_installed();
    if (argc < 2 || !strcmp(argv[1], "liste")) {
        if (argc < 2) printf("Kullanım: kur <ad> | kur liste | kur guncelle | kur sil <ad> | kur kaynak [adres]\n");
        return list();
    }
    if (!strcmp(argv[1], "sil")) {
        if (argc < 3) { eprintf("Kullanım: kur sil <ad>\n"); return 1; }
        return remove_pkg(argv[2]);
    }
    if (!strcmp(argv[1], "kaynak")) {
        if (argc < 3) { printf("Paket kaynağı: %s\n", source); return 0; }
        return set_source(argv[2]);
    }
    if (!fetch_index()) return 1;
    if (!strcmp(argv[1], "guncelle")) {
        int updated = 0, failed = 0;
        for (int i = 0; i < ninst; i++) {
            struct pkg *p = find_pkg(inst[i].name);
            if (!p || !strcmp(p->ver, inst[i].ver)) continue;
            if (install(inst[i].name, true)) updated++; else failed++;
        }
        if (!updated && !failed) printf("Her şey güncel (%d paket kurulu)\n", ninst);
        return failed ? 1 : 0;
    }
    int failed = 0;
    for (int i = 1; i < argc; i++) if (!install(argv[i], false)) failed++;
    return failed ? 1 : 0;
}
