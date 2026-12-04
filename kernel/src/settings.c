// Kalıcı sistem ayarları. Tablo tabanlı: her ayarın doğrulayıcısı ve uygulayıcısı var.
// Dosya biçimi (/sistem/ayarlar.txt), elle de düzenlenebilir:
//   # yorum
//   duvar=gece
//   ses=60
// Bilinmeyen anahtar ve geçersiz değerler okunurken yok sayılır (varsayılan kalır).
#include "settings.h"
#include "vfs.h"
#include "kprintf.h"
#include "format.h"
#include "keyboard.h"
#include "sound.h"
#include "ui.h"

static size_t slen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
static bool streq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static bool prefix_eq(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) if (a[i] != b[i]) return false;
    return true;
}

#define VAL_MAX 24

struct setting {
    const char *key, *desc, *choices, *def;
    bool (*valid)(const struct setting *s, const char *v);
    void (*apply)(const char *v);
    char value[VAL_MAX];
};

static int clock_offset_min;
static bool show_seconds = true;

// ---- yardımcılar ----------------------------------------------------------------

static bool parse_int(const char *s, int *out) {
    bool neg = false;
    if (*s == '+' || *s == '-') neg = *s++ == '-';
    if (!*s) return false;
    int v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || v > 100000) return false;
        v = v * 10 + (*s - '0');
    }
    *out = neg ? -v : v;
    return true;
}

// choices "a|b|c" içinde v var mı
static bool in_choices(const struct setting *s, const char *v) {
    size_t n = slen(v);
    for (const char *c = s->choices; *c; ) {
        const char *e = c;
        while (*e && *e != '|') e++;
        if ((size_t)(e - c) == n && prefix_eq(c, v, n)) return true;
        c = *e ? e + 1 : e;
    }
    return false;
}

static bool valid_volume(const struct setting *s, const char *v) {
    (void)s;
    int x;
    return parse_int(v, &x) && x >= 0 && x <= 100 && v[0] != '+' && v[0] != '-';
}

// Saat farkı: "+3", "-5", "+5:30" (saat[:dakika]) ya da "0"; -12:00 .. +14:00
static bool parse_offset(const char *v, int *min) {
    char h[8] = { 0 };
    size_t i = 0;
    while (v[i] && v[i] != ':' && i < sizeof h - 1) { h[i] = v[i]; i++; }
    int hh, mm = 0;
    if (!parse_int(h, &hh)) return false;
    if (v[i] == ':') {
        if (!parse_int(v + i + 1, &mm) || mm < 0 || mm > 59 || v[i + 1] == '+' || v[i + 1] == '-') return false;
    } else if (v[i]) {
        return false;
    }
    int total = (hh < 0 || v[0] == '-') ? hh * 60 - mm : hh * 60 + mm;
    if (total < -12 * 60 || total > 14 * 60) return false;
    *min = total;
    return true;
}

static bool valid_offset(const struct setting *s, const char *v) { (void)s; int m; return parse_offset(v, &m); }

// ---- uygulayıcılar ----------------------------------------------------------------

static void apply_wallpaper(const char *v) { ui_set_wallpaper(v); }
static void apply_volume(const char *v) { int x = 80; parse_int(v, &x); sound_set_master((uint32_t)x); }
static void apply_keyboard(const char *v) { keyboard_set_layout(streq(v, "us") ? KBD_LAYOUT_US : KBD_LAYOUT_TR_Q); }
static void apply_offset(const char *v) { int m = 0; parse_offset(v, &m); clock_offset_min = m; ui_refresh_clock(); }
static void apply_seconds(const char *v) { show_seconds = streq(v, "evet"); ui_refresh_clock(); }

static struct setting table[] = {
    { "duvar",     "duvar kağıdı",                 "anka|gece|deniz|orman|gri", "anka", NULL,          apply_wallpaper, "" },
    { "ses",       "ana ses seviyesi (%)",         "0-100",                     "80",   valid_volume,  apply_volume,    "" },
    { "klavye",    "klavye düzeni",                "tr|us",                     "tr",   NULL,          apply_keyboard,  "" },
    { "saat_farki","saate eklenecek fark (saat[:dk])", "-12..+14",              "0",    valid_offset,  apply_offset,    "" },
    { "saniye",    "saatte saniye gösterilsin",    "evet|hayir",                "evet", NULL,          apply_seconds,   "" },
};
#define NSET (int)(sizeof table / sizeof table[0])

static struct setting *find(const char *key) {
    for (int i = 0; i < NSET; i++)
        if (streq(table[i].key, key)) return &table[i];
    return NULL;
}

static bool valid(const struct setting *s, const char *v) {
    if (slen(v) >= VAL_MAX || !*v) return false;
    return s->valid ? s->valid(s, v) : in_choices(s, v);
}

// ---- dosya --------------------------------------------------------------------------

static void save(void) {
    char buf[1024];
    size_t n = (size_t)ksnprintf(buf, sizeof buf, "# AnkaOS ayarları (ayar komutu ya da Ayarlar uygulaması yazar)\n");
    for (int i = 0; i < NSET && n < sizeof buf; i++)
        n += (size_t)ksnprintf(buf + n, sizeof buf - n, "%s=%s\n", table[i].key, table[i].value);
    struct vnode *f;
    vfs_mkdir(vfs_root(), "/sistem", true, NULL);
    if (vfs_create(vfs_root(), SETTINGS_FILE, &f) == VFS_OK) vfs_write(f, buf, n, false);
}

void settings_load(void) {
    for (int i = 0; i < NSET; i++) ksnprintf(table[i].value, VAL_MAX, "%s", table[i].def);
    struct vnode *f;
    if (vfs_resolve(vfs_root(), SETTINGS_FILE, &f) == VFS_OK) {
        char buf[1024];
        int64_t len = vfs_read(f, 0, buf, sizeof buf - 1);
        if (len < 0) len = 0;
        buf[len] = 0;
        for (char *line = buf; *line; ) {
            char *end = line;
            while (*end && *end != '\n') end++;
            char *next = *end ? end + 1 : end;
            *end = 0;
            if (end > line && end[-1] == '\r') end[-1] = 0;
            char *eq = line;
            while (*eq && *eq != '=') eq++;
            if (line[0] != '#' && *eq == '=') {
                *eq = 0;
                struct setting *s = find(line);
                if (s && valid(s, eq + 1)) ksnprintf(s->value, VAL_MAX, "%s", eq + 1);
            }
            line = next;
        }
    }
    for (int i = 0; i < NSET; i++) table[i].apply(table[i].value);
}

int settings_set(const char *key, const char *value) {
    struct setting *s = find(key);
    if (!s) return SETTING_UNKNOWN;
    if (!valid(s, value)) return SETTING_INVALID;
    ksnprintf(s->value, VAL_MAX, "%s", value);
    s->apply(s->value);
    save();
    return SETTING_OK;
}

bool settings_get(const char *key, char *out, size_t n) {
    struct setting *s = find(key);
    if (!s) return false;
    ksnprintf(out, n, "%s", s->value);
    return true;
}

int settings_count(void) { return NSET; }

bool settings_entry(int i, const char **key, const char **value, const char **desc, const char **choices) {
    if (i < 0 || i >= NSET) return false;
    *key = table[i].key;
    *value = table[i].value;
    *desc = table[i].desc;
    *choices = table[i].choices;
    return true;
}

int settings_clock_offset_min(void) { return clock_offset_min; }
bool settings_show_seconds(void) { return show_seconds; }
