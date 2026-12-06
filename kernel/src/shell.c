// AnkaOS shell: satır düzenleme, geçmiş (yukarı/aşağı ok) ve yerleşik komutlar.
// Şimdilik kernel içinde çalışıyor; user space gelince ayrı bir programa taşınacak.
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "shell.h"
#include "console.h"
#include "kprintf.h"
#include "keyboard.h"
#include "timer.h"
#include "irq.h"
#include "io.h"
#include "ai.h"
#include "ui.h"
#include "mm.h"
#include "mouse.h"
#include "sched.h"
#include "vfs.h"
#include "gfx.h"
#include "rtc.h"
#include "store.h"
#include "ahci.h"
#include "pci.h"
#include "process.h"
#include "net.h"
#include "fat.h"
#include "smp.h"
#include "uwin.h"
#include "usb.h"
#include "nvme.h"
#include "sound.h"
#include "settings.h"

#define LINE_MAX     200
#define HISTORY_SIZE 16
#define MAX_ARGS     16

#define COLOR_PROMPT 0xF48C06
#define COLOR_TEXT   0xE0DED4
#define COLOR_DIM    0x8D8B85
#define COLOR_ERR    0xEF476F
#define COLOR_MARK   0x4CC9F0
#define COLOR_DIR    0x4CC9F0
#define COLOR_PATH   0x7FD1AE

// Satır, Unicode kod noktası dizisi olarak tutulur (backspace bir karakteri tam siler).
static uint32_t line[LINE_MAX];
static size_t line_len;

static uint32_t history[HISTORY_SIZE][LINE_MAX];
static size_t history_len[HISTORY_SIZE];
static int history_count;

// ---- yardımcılar -------------------------------------------------------------

static size_t utf8_encode(uint32_t cp, char *out) {
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    out[0] = (char)(0xE0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
}

static bool streq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static struct vnode *cwd;     // çalışma dizini

static void prompt(void) {
    char path[VFS_PATH_MAX];
    vfs_path(cwd ? cwd : vfs_root(), path, sizeof path);
    console_set_color(COLOR_PROMPT);
    kprintf("anka");
    console_set_color(COLOR_DIM);
    kprintf(":");
    console_set_color(COLOR_PATH);
    kprintf("%s", path);
    console_set_color(COLOR_DIM);
    kprintf("> ");
    console_set_color(COLOR_TEXT);
}

static void erase_line_on_screen(void) {
    for (size_t i = 0; i < line_len; i++) console_putc('\b');
}

static void echo_codepoint(uint32_t cp) {
    char buf[5];
    size_t n = utf8_encode(cp, buf);
    buf[n] = '\0';
    kprintf("%s", buf); // ekran + seri port (seri log testlerde yazılanı görmek için)
}

static void set_line(const uint32_t *src, size_t len) {
    erase_line_on_screen();
    line_len = 0;
    for (size_t i = 0; i < len; i++) {
        line[line_len++] = src[i];
        console_putc(src[i]);
    }
}

// ---- komutlar ----------------------------------------------------------------

static void cmd_help(int argc, char **argv);

static void cmd_clear(int argc, char **argv) { (void)argc; (void)argv; console_clear(); }

static void fs_error(const char *what, const char *path, int err) {
    console_set_color(COLOR_ERR);
    kprintf("%s: %s: %s\n", what, path, vfs_strerror(err));
    console_set_color(COLOR_TEXT);
}

// echo metin            -> ekrana
// echo metin > dosya    -> dosyaya yaz (üzerine)
// echo metin >> dosya   -> dosyanın sonuna ekle
static void cmd_echo(int argc, char **argv) {
    int redirect = -1;
    for (int i = 1; i < argc; i++)
        if (streq(argv[i], ">") || streq(argv[i], ">>")) { redirect = i; break; }
    int end = redirect < 0 ? argc : redirect;

    if (redirect < 0) {
        for (int i = 1; i < end; i++) kprintf("%s%s", argv[i], i + 1 < end ? " " : "");
        kprintf("\n");
        return;
    }
    if (redirect + 1 >= argc) { kprintf("Kullanım: echo metin > dosya\n"); return; }
    const char *path = argv[redirect + 1];
    struct vnode *f;
    int r = vfs_create(cwd, path, &f);
    if (r != VFS_OK) { fs_error("echo", path, r); return; }
    bool append = argv[redirect][1] == '>';
    if (!append) vfs_write(f, "", 0, false);   // üzerine yazarken önce boşalt
    for (int i = 1; i < end; i++) {
        size_t len = 0;
        while (argv[i][len]) len++;
        vfs_write(f, argv[i], len, true);
        vfs_write(f, i + 1 < end ? " " : "\n", 1, true);
    }
}

static void cmd_uptime(int argc, char **argv) {
    (void)argc; (void)argv;
    uint64_t ms = timer_ticks() * 1000 / TIMER_HZ;
    uint64_t s = ms / 1000;
    kprintf("Açık kalma süresi: %lu sa %lu dk %lu sn (%lu ms)\n", s / 3600, (s / 60) % 60, s % 60, ms);
}

// bildir metin...: sağ üstte bildirim gösterir; argümansız: son bildirimler
static void cmd_bildir(int argc, char **argv) {
    if (argc < 2) {
        if (!ui_notify_history(0)) { kprintf("Henüz bildirim yok. Örnek: bildir Toplantı 10 dakika sonra\n"); return; }
        for (int i = 19; i >= 0; i--) {
            const char *h = ui_notify_history(i);
            if (h) kprintf("  %s\n", h);
        }
        return;
    }
    char text[1024];                    // ui_notify gerekirse karakter sınırında kısaltıp "..." ekler
    size_t n = 0;
    for (int i = 1; i < argc && n < sizeof text - 1; i++) {
        if (i > 1) text[n++] = ' ';
        for (const char *p = argv[i]; *p && n < sizeof text - 1; p++) text[n++] = *p;
    }
    text[n] = 0;
    ui_notify(text);
}

static void cmd_about(int argc, char **argv) {
    (void)argc; (void)argv;
    console_set_color(COLOR_PROMPT);
    kprintf("AnkaOS");
    console_set_color(COLOR_TEXT);
    kprintf(" v%s: sıfırdan yazılmış x86_64 hobi işletim sistemi\n", ANKAOS_VERSION);
    kprintf("Kaynak: github.com/kaanst1/AnkaOS\n");
}

static void cmd_layout(int argc, char **argv) {
    if (argc >= 2 && (streq(argv[1], "tr") || streq(argv[1], "us"))) settings_set("klavye", argv[1]);   // kalıcı
    else if (argc >= 2) { kprintf("Kullanım: layout [tr|us]\n"); return; }
    kprintf("Klavye düzeni: %s\n", keyboard_get_layout() == KBD_LAYOUT_TR_Q ? "Türkçe Q (tr)" : "US (us)");
}

static void cmd_history(int argc, char **argv) {
    (void)argc; (void)argv;
    for (int i = 0; i < history_count; i++) {
        kprintf("%3d  ", i + 1);
        for (size_t j = 0; j < history_len[i]; j++) {
            char buf[4];
            size_t n = utf8_encode(history[i][j], buf);
            buf[n] = '\0';
            kprintf("%s", buf);
        }
        kprintf("\n");
    }
}

static void cmd_sleep(int argc, char **argv) {
    uint64_t ms = 0;
    if (argc < 2) { kprintf("Kullanım: sleep <milisaniye>\n"); return; }
    for (const char *p = argv[1]; *p >= '0' && *p <= '9'; p++) ms = ms * 10 + (uint64_t)(*p - '0');
    uint64_t start = timer_ticks();
    timer_sleep_ms(ms);
    kprintf("%lu ms uyundu (ölçülen: %lu tick)\n", ms, timer_ticks() - start);
}

static void line_to_utf8(char *buf) {
    size_t n = 0;
    for (size_t i = 0; i < line_len; i++) n += utf8_encode(line[i], buf + n);
    buf[n] = '\0';
}

static void mark_prompt(void) {
    console_set_color(COLOR_DIM);
    kprintf("sen> ");
    console_set_color(COLOR_TEXT);
}

static bool read_line(void (*prompt_fn)(void));
static void add_history(void);

static void cmd_mark(int argc, char **argv) {
    static char buf[LINE_MAX * 3 + 1];

    if (argc >= 2 && streq(argv[1], "--yeni")) { ai_reset(); return; }

    if (argc >= 2) {    // tek seferlik soru: mark <soru>
        size_t n = 0;
        for (int i = 1; i < argc; i++) {
            for (const char *p = argv[i]; *p && n < sizeof buf - 2; p++) buf[n++] = *p;
            if (i + 1 < argc) buf[n++] = ' ';
        }
        buf[n] = '\0';
        ai_ask(buf);
        return;
    }

    // Sohbet modu
    if (!ai_available()) { ai_ask(""); return; } // bağlantı hatasını ai.c anlatır
    console_set_color(COLOR_MARK);
    kprintf("Mark ile sohbet");
    console_set_color(COLOR_DIM);
    kprintf(" (çıkmak için: çık veya Ctrl+C, yeni sohbet: /yeni)\n");
    console_set_color(COLOR_TEXT);
    for (;;) {
        if (!read_line(mark_prompt)) return;
        line_to_utf8(buf);
        if (buf[0] == '\0') continue;
        add_history();
        if (streq(buf, "çık") || streq(buf, "cik") || streq(buf, "exit")) return;
        if (streq(buf, "/yeni")) { ai_reset(); continue; }
        ai_ask(buf);
    }
}

static void print_size(uint64_t bytes) {
    if (bytes >= (1ULL << 20)) kprintf("%lu.%lu MiB", bytes >> 20, ((bytes & 0xFFFFF) * 10) >> 20);
    else if (bytes >= 1024) kprintf("%lu KiB", bytes >> 10);
    else kprintf("%lu B", bytes);
}

static void cmd_mem(int argc, char **argv) {
    struct pmm_stats p;
    struct heap_stats h;
    pmm_get_stats(&p);
    heap_get_stats(&h);
    if (argc > 1 && streq(argv[1], "ham")) {      // testler için tek satır, tam sayılar
        struct vfs_stats fs;
        vfs_stats(&fs);
        static struct task_info ti[128];
        kprintf("sayfa=%lu heap=%lu blok=%lu gorev=%lu dosya=%lu heap_saglam=%d\n", p.used_pages, h.used_bytes,
                h.blocks - h.free_blocks, (uint64_t)sched_list(ti, 128), fs.files, heap_check() ? 1 : 0);
        return;
    }
    console_set_color(COLOR_PROMPT); kprintf("Fiziksel bellek\n"); console_set_color(COLOR_TEXT);
    kprintf("  kullanılabilir   "); print_size(p.usable_pages * PAGE_SIZE); kprintf("\n");
    kprintf("  kullanımda       "); print_size(p.used_pages * PAGE_SIZE);
    kprintf("  (%lu sayfa)\n", p.used_pages);
    kprintf("  boş              "); print_size((p.usable_pages - p.used_pages) * PAGE_SIZE); kprintf("\n");
    kprintf("  önyükleyicide    "); print_size(p.reclaimable_pages * PAGE_SIZE); kprintf("  (henüz geri alınmadı)\n");
    console_set_color(COLOR_PROMPT); kprintf("Kernel heap\n"); console_set_color(COLOR_TEXT);
    kprintf("  eşlenmiş         "); print_size(h.mapped_bytes); kprintf("\n");
    kprintf("  kullanımda       "); print_size(h.used_bytes); kprintf("\n");
    kprintf("  boş              "); print_size(h.free_bytes);
    kprintf("  (%lu blok, %lu boş)\n", h.blocks, h.free_blocks);
    struct vfs_stats fs;
    vfs_stats(&fs);
    console_set_color(COLOR_PROMPT); kprintf("Dosya sistemi (RAM)\n"); console_set_color(COLOR_TEXT);
    kprintf("  %lu dosya, %lu dizin, ", fs.files, fs.dirs);
    print_size(fs.bytes);
    kprintf("\n");
}

static uint64_t rng_state = 0x2545F4914F6CDD1DULL;
static uint64_t rng(void) { // xorshift64
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}

static void cmd_memtest(int argc, char **argv) {
    (void)argc; (void)argv;
    enum { SLOTS = 64, ROUNDS = 3000 };
    static uint8_t *ptr[SLOTS];
    static uint32_t len[SLOTS];
    struct heap_stats before;
    heap_get_stats(&before);
    rng_state ^= timer_ticks();
    uint64_t start = timer_ticks(), allocs = 0, errors = 0;

    // 1) Rastgele boyutlarda ayır/serbest bırak; her bloğa kendine özgü desen yaz ve doğrula
    for (int r = 0; r < ROUNDS && !errors; r++) {
        int i = (int)(rng() % SLOTS);
        if (ptr[i]) {
            for (uint32_t k = 0; k < len[i]; k++)
                if (ptr[i][k] != (uint8_t)(i * 31 + k)) { errors++; break; }
            kfree(ptr[i]);
            ptr[i] = NULL;
        } else {
            len[i] = (uint32_t)(rng() % 20000) + 1;
            ptr[i] = kmalloc(len[i]);
            if (!ptr[i]) { errors++; break; }
            for (uint32_t k = 0; k < len[i]; k++) ptr[i][k] = (uint8_t)(i * 31 + k);
            allocs++;
        }
    }
    for (int i = 0; i < SLOTS; i++) {
        if (ptr[i]) {
            for (uint32_t k = 0; k < len[i]; k++)
                if (ptr[i][k] != (uint8_t)(i * 31 + k)) { errors++; break; }
            kfree(ptr[i]);
            ptr[i] = NULL;
        }
    }

    // 2) Büyük blok: heap'i büyütmeye zorla, her sayfaya dokun
    uint64_t big_size = 8ULL << 20;
    uint64_t *big = kmalloc(big_size);
    if (!big) errors++;
    else {
        for (uint64_t k = 0; k < big_size / 8; k += 512) big[k] = k;
        for (uint64_t k = 0; k < big_size / 8; k += 512) if (big[k] != k) { errors++; break; }
        kfree(big);
    }

    struct heap_stats after;
    heap_get_stats(&after);
    bool intact = heap_check();
    bool leak = after.used_bytes != before.used_bytes;

    kprintf("%lu ayırma, %lu ms, heap şimdi ", allocs, (timer_ticks() - start) * 1000 / TIMER_HZ);
    print_size(after.mapped_bytes);
    kprintf(" (%lu blok)\n", after.blocks);
    if (!errors && intact && !leak) {
        console_set_color(0x06D6A0); kprintf("memtest geçti"); console_set_color(COLOR_TEXT);
        kprintf(": veri bozulması yok, sızıntı yok, boş bloklar birleşti\n");
    } else {
        console_set_color(COLOR_ERR);
        kprintf("memtest BAŞARISIZ: %lu hata, bütünlük=%s, sızıntı=%s\n", errors,
                intact ? "tamam" : "BOZUK", leak ? "VAR" : "yok");
        console_set_color(COLOR_TEXT);
    }
}

static void cmd_open(int argc, char **argv) {
    if (argc < 2 || !ui_open(argv[1])) {
        kprintf("Kullanım: open terminal|sistem|hakkinda\n");
    }
}

static void cmd_windows(int argc, char **argv) {
    (void)argc; (void)argv;
    ui_list_windows();
    uint64_t seen, dropped, packets;
    mouse_debug(&seen, &dropped, &packets);
    kprintf("  fare: %lu bayt, %lu paket, %lu atılan bayt\n", seen, packets, dropped);
}

static void print_padded(const char *name, const char *suffix, int width);

static void cmd_ps(int argc, char **argv) {
    (void)argc; (void)argv;
    static const char *states[] = { "hazır", "çalışıyor", "uyuyor", "bitti", "askıda" };
    struct task_info t[32];
    int n = sched_list(t, 32);
    uint64_t now = timer_ticks();
    console_set_color(COLOR_DIM);
    kprintf("  %-4s %-12s %-6s %-10s %10s %6s\n", "ID", "AD", "MOD", "DURUM", "CPU (ms)", "CPU %");
    console_set_color(COLOR_TEXT);
    for (int i = 0; i < n; i++) {
        uint64_t life = now - t[i].created_tick;
        uint64_t pct = life ? t[i].cpu_ticks * 100 / life : 0;
        kprintf("  %-4lu %-12s %-6s ", t[i].id, t[i].name, t[i].is_user ? "ring3" : "kernel");
        print_padded(states[t[i].state], "", 10);
        kprintf(" %10lu %5lu%%\n", t[i].cpu_ticks * 1000 / TIMER_HZ, pct);
    }
    kprintf("  %d görev, %lu bağlam değişimi\n", n, sched_switch_count());
}

static void cmd_demo(int argc, char **argv) {
    bool busy = argc >= 2 && (streq(argv[1], "yogun") || streq(argv[1], "yoğun"));
    uint64_t id = ui_spawn_demo(busy);
    if (id) kprintf("Demo görevi #%lu başladı (%s). Kapatmak için pencereyi kapat ya da: kill %lu\n",
                    id, busy ? "yoğun: hiç uyumaz" : "sakin", id);
    else kprintf("Demo başlatılamadı\n");
}

static void cmd_kill(int argc, char **argv) {
    uint64_t id = 0;
    if (argc < 2) { kprintf("Kullanım: kill <görev id>  (id'ler için: ps)\n"); return; }
    for (const char *p = argv[1]; *p >= '0' && *p <= '9'; p++) id = id * 10 + (uint64_t)(*p - '0');
    if (task_kill(id)) kprintf("Görev #%lu'e durma sinyali gönderildi\n", id);
    else kprintf("Görev #%lu bulunamadı ya da sonlandırılamaz (shell/ui/idle)\n", id);
}

static void print_time(struct rtc_time *t) {
    kprintf("%02u.%02u %02u:%02u", t->day, t->month, t->hour, t->minute);
}

// Adı yazıp karakter sayısına (bayt değil: Türkçe harfler 2 bayt) göre boşlukla doldurur
static void print_padded(const char *name, const char *suffix, int width) {
    kprintf("%s%s", name, suffix);
    int chars = (int)(gfx_text_width(name) + gfx_text_width(suffix)) / 8;
    for (int i = chars; i < width; i++) kprintf(" ");
}

static void cmd_ls(int argc, char **argv) {
    const char *path = argc >= 2 ? argv[1] : ".";
    struct vnode *d;
    int r = vfs_resolve(cwd, path, &d);
    if (r != VFS_OK) { fs_error("ls", path, r); return; }
    if (d->type == VFS_FILE) {
        kprintf("  ");
        print_padded(d->name, "", 28);
        kprintf(" %8lu B  ", d->size);
        print_time(&d->mtime);
        kprintf("\n");
        return;
    }
    int count = 0;
    for (struct vnode *c = d->first_child; c; c = c->next_sibling, count++) {
        kprintf("  ");
        if (c->type == VFS_DIR) {
            console_set_color(COLOR_DIR);
            print_padded(c->name, "/", 28);
            console_set_color(COLOR_TEXT);
            kprintf(" %8s    ", "dizin");
        } else {
            print_padded(c->name, "", 28);
            kprintf(" %8lu B  ", c->size);
        }
        console_set_color(COLOR_DIM);
        print_time(&c->mtime);
        console_set_color(COLOR_TEXT);
        kprintf("\n");
    }
    if (count == 0) { console_set_color(COLOR_DIM); kprintf("  (boş)\n"); console_set_color(COLOR_TEXT); }
}

static void cmd_cd(int argc, char **argv) {
    const char *path = argc >= 2 ? argv[1] : "/";
    struct vnode *d;
    int r = vfs_resolve(cwd, path, &d);
    if (r == VFS_OK && d->type != VFS_DIR) r = VFS_ENOTDIR;
    if (r != VFS_OK) { fs_error("cd", path, r); return; }
    cwd = d;
}

static void cmd_pwd(int argc, char **argv) {
    (void)argc; (void)argv;
    char path[VFS_PATH_MAX];
    vfs_path(cwd, path, sizeof path);
    kprintf("%s\n", path);
}

static void cmd_cat(int argc, char **argv) {
    if (argc < 2) { kprintf("Kullanım: cat dosya\n"); return; }
    for (int i = 1; i < argc; i++) {
        struct vnode *f;
        int r = vfs_resolve(cwd, argv[i], &f);
        if (r == VFS_OK && f->type == VFS_DIR) r = VFS_EISDIR;
        if (r != VFS_OK) { fs_error("cat", argv[i], r); continue; }
        // Parça parça bas; çok baytlı UTF-8 karakterleri parçalar arasında bölme
        char buf[257];
        uint64_t off = 0;
        bool last_nl = true;
        for (;;) {
            int64_t n = vfs_read(f, off, buf, 256);
            if (n <= 0) break;
            int64_t cut = n;
            if (off + (uint64_t)n < f->size)
                while (cut > 0 && ((uint8_t)buf[cut - 1] & 0xC0) == 0x80) cut--;  // devam baytı
            if (cut > 0 && ((uint8_t)buf[cut - 1] & 0xC0) == 0xC0 && off + (uint64_t)n < f->size) cut--; // yarım başlangıç
            if (cut <= 0) cut = n;
            buf[cut] = '\0';
            kprintf("%s", buf);
            last_nl = buf[cut - 1] == '\n';
            off += (uint64_t)cut;
        }
        if (!last_nl) kprintf("\n");
    }
}

static void cmd_mkdir(int argc, char **argv) {
    bool parents = argc >= 2 && streq(argv[1], "-p");
    int first = parents ? 2 : 1;
    if (argc <= first) { kprintf("Kullanım: mkdir [-p] dizin\n"); return; }
    for (int i = first; i < argc; i++) {
        int r = vfs_mkdir(cwd, argv[i], parents, NULL);
        if (r != VFS_OK) fs_error("mkdir", argv[i], r);
    }
}

static void cmd_touch(int argc, char **argv) {
    if (argc < 2) { kprintf("Kullanım: touch dosya\n"); return; }
    for (int i = 1; i < argc; i++) {
        struct vnode *f;
        int r = vfs_create(cwd, argv[i], &f);
        if (r != VFS_OK) fs_error("touch", argv[i], r);
        else rtc_read(&f->mtime);
    }
}

static void cmd_rm(int argc, char **argv) {
    bool recursive = argc >= 2 && streq(argv[1], "-r");
    int first = recursive ? 2 : 1;
    if (argc <= first) { kprintf("Kullanım: rm [-r] yol\n"); return; }
    for (int i = first; i < argc; i++) {
        int r = vfs_remove(cwd, argv[i], recursive, cwd);
        if (r != VFS_OK) fs_error("rm", argv[i], r);
    }
}

static void cmd_cp(int argc, char **argv) {
    if (argc != 3) { kprintf("Kullanım: cp kaynak hedef\n"); return; }
    struct vnode *src, *dst;
    int r = vfs_resolve(cwd, argv[1], &src);
    if (r == VFS_OK && src->type == VFS_DIR) r = VFS_EISDIR;
    if (r != VFS_OK) { fs_error("cp", argv[1], r); return; }
    // Hedef bir dizinse içine aynı adla kopyala
    char target[VFS_PATH_MAX];
    struct vnode *d;
    if (vfs_resolve(cwd, argv[2], &d) == VFS_OK && d->type == VFS_DIR) {
        vfs_path(d, target, sizeof target);
        size_t n = 0;
        while (target[n]) n++;
        if (n > 1 && n < sizeof target - 1) target[n++] = '/';
        for (size_t i = 0; src->name[i] && n < sizeof target - 1; i++) target[n++] = src->name[i];
        target[n] = '\0';
    } else {
        size_t n = 0;
        for (; argv[2][n] && n < sizeof target - 1; n++) target[n] = argv[2][n];
        target[n] = '\0';
    }
    r = vfs_create(cwd, target, &dst);
    if (r == VFS_OK && dst == src) return;
    if (r == VFS_OK) {
        uint8_t *tmp = kmalloc(src->size ? src->size : 1);
        if (!tmp) r = VFS_ENOMEM;
        else {
            int64_t n = vfs_read(src, 0, tmp, src->size);
            r = vfs_write(dst, tmp, (uint64_t)(n > 0 ? n : 0), false);
            kfree(tmp);
        }
    }
    if (r != VFS_OK) fs_error("cp", target, r);
}

static void tree_walk(struct vnode *d, char *prefix, size_t plen, int *dirs, int *files) {
    for (struct vnode *c = d->first_child; c; c = c->next_sibling) {
        bool last = c->next_sibling == NULL;
        console_set_color(COLOR_DIM);
        kprintf("%s%s", prefix, last ? "`-- " : "|-- ");
        if (c->type == VFS_DIR) {
            console_set_color(COLOR_DIR);
            kprintf("%s/\n", c->name);
            console_set_color(COLOR_TEXT);
            (*dirs)++;
            if (plen + 4 < 128) {
                const char *add = last ? "    " : "|   ";
                for (int i = 0; i < 4; i++) prefix[plen + i] = add[i];
                prefix[plen + 4] = '\0';
                tree_walk(c, prefix, plen + 4, dirs, files);
                prefix[plen] = '\0';
            }
        } else {
            console_set_color(COLOR_TEXT);
            kprintf("%s", c->name);
            console_set_color(COLOR_DIM);
            kprintf("  (%lu B)\n", c->size);
            console_set_color(COLOR_TEXT);
            (*files)++;
        }
    }
}

static void cmd_tree(int argc, char **argv) {
    const char *path = argc >= 2 ? argv[1] : ".";
    struct vnode *d;
    int r = vfs_resolve(cwd, path, &d);
    if (r == VFS_OK && d->type != VFS_DIR) r = VFS_ENOTDIR;
    if (r != VFS_OK) { fs_error("tree", path, r); return; }
    char full[VFS_PATH_MAX];
    vfs_path(d, full, sizeof full);
    console_set_color(COLOR_DIR);
    kprintf("%s\n", full);
    console_set_color(COLOR_TEXT);
    char prefix[132] = "";
    int dirs = 0, files = 0;
    tree_walk(d, prefix, 0, &dirs, &files);
    kprintf("%d dizin, %d dosya\n", dirs, files);
}

static void sync_before_exit(void) {
    struct store_info si;
    store_get_info(&si);
    if (si.disk && si.dirty) {
        kprintf("Kaydedilmemiş değişiklikler diske yazılıyor... ");
        kprintf(store_sync() ? "tamam\n" : "BAŞARISIZ\n");
    }
}

static void cmd_sync(int argc, char **argv) {
    (void)argc; (void)argv;
    if (fat_dirty()) kprintf(fat_sync() == 0 ? "FAT32 birimi (/fat) yazıldı\n" : "FAT32 birimi yazılamadı\n");
    struct store_info si;
    store_get_info(&si);
    if (!si.disk) { kprintf("Disk yok: dosyalar kalıcı değil\n"); return; }
    if (store_sync()) {
        store_get_info(&si);
        kprintf("Diske yazıldı: görüntü #%lu, yuva %d, ", si.generation, si.slot);
        print_size(si.bytes);
        kprintf("\n");
    } else {
        kprintf("Diske yazılamadı\n");
    }
}

static void print_line(const char *line) { kprintf("  %s\n", line); }

static void cmd_disk(int argc, char **argv) {
    const struct disk_info *d = disk_get();
    if (!d->present) {
        kprintf("Disk yok (SATA/NVMe). Denetleyici durumu:\n");
        ahci_debug(print_line);
        nvme_debug(print_line);
        return;
    }
    if (argc >= 2 && streq(argv[1], "sifirla")) {
        if (argc < 3 || !streq(argv[2], "evet")) {
            kprintf("Diskteki tüm dosyalar silinir, sonraki açılış initrd'den başlar.\n");
            kprintf("Emin misin? Onaylamak için: disk sifirla evet\n");
            return;
        }
        kprintf(store_wipe() ? "Disk sıfırlandı. Bu oturumdaki değişiklikler artık kaydedilmeyecek.\n"
                             : "Disk sıfırlanamadı (AnkaOS diski değil; başka disklere dokunulmaz)\n");
        return;
    }
    struct store_info si;
    store_get_info(&si);
    console_set_color(COLOR_PROMPT); kprintf("Disk\n"); console_set_color(COLOR_TEXT);
    kprintf("  model            %s (%s %d)\n", d->model, d->bus, d->port);
    kprintf("  boyut            "); print_size(d->sectors * SECTOR_SIZE);
    kprintf("  (%lu sektör)\n", d->sectors);
    for (int i = 1; i < disk_total(); i++) {
        const struct disk_info *o = disk_get_n(i);
        kprintf("  disk %d           %s (%s %d), ", i, o->model, o->bus, o->port);
        print_size(o->sectors * SECTOR_SIZE); kprintf("\n");
    }
    console_set_color(COLOR_PROMPT); kprintf("Kalıcı dosya sistemi\n"); console_set_color(COLOR_TEXT);
    kprintf("  son görüntü      #%lu, yuva %d, ", si.generation, si.slot); print_size(si.bytes); kprintf("\n");
    kprintf("  yuva kapasitesi  "); print_size(si.slot_bytes); kprintf("\n");
    kprintf("  bu oturumda      %lu kez yazıldı\n", si.syncs);
    kprintf("  durum            %s\n", si.dirty ? "kaydedilmemiş değişiklik var" : "diskle aynı");
}

static void cmd_ses(int argc, char **argv) {
    if (!sound_ready()) { kprintf("Ses kartı yok (QEMU: -device intel-hda -device hda-output)\n"); return; }
    if (argc >= 2 && streq(argv[1], "test")) {
        // Do-mi-sol-do arpej + akor
        static const uint32_t notes[] = { 523, 659, 784, 1047 };
        for (int i = 0; i < 4; i++) sound_tone(notes[i], 180, 60, SOUND_SINE, (uint32_t)i * 200);
        for (int i = 0; i < 3; i++) sound_tone(notes[i], 600, 40, SOUND_SINE, 850);
        kprintf("Melodi çalınıyor (do-mi-sol-do)\n");
        return;
    }
    if (argc >= 2 && streq(argv[1], "bip")) { sound_tone(880, 150, 70, SOUND_SQUARE, 0); return; }
    if (argc >= 2 && streq(argv[1], "sustur")) { sound_stop(); kprintf("Susturuldu\n"); return; }
    if (argc >= 2 && argv[1][0] >= '0' && argv[1][0] <= '9') {
        if (settings_set("ses", argv[1]) != SETTING_OK) { kprintf("Ses seviyesi 0-100 olmalı\n"); return; }
        kprintf("Ana ses: %u%%\n", sound_get_master());
        return;
    }
    struct sound_info si;
    sound_get_info(&si);
    kprintf("  Intel HDA, %s\n  çıkış: %s (pin %d -> DAC %d), 48 kHz 16 bit stereo\n", si.codec, si.pin_kind, si.out_nid, si.dac_nid);
    kprintf("  ana ses %u%%, çalan ses %d, toplam %lu sn çalındı\n", sound_get_master(), sound_active_voices(), si.frames_played / 48000);
    kprintf("  Kullanım: ses test | ses bip | ses <0-100> | ses sustur\n");
}

static void cmd_ayar(int argc, char **argv) {
    if (argc == 1) {
        for (int i = 0; i < settings_count(); i++) {
            const char *k, *v, *d, *c;
            settings_entry(i, &k, &v, &d, &c);
            console_set_color(0xF48C06);
            kprintf("  %-11s", k);
            console_set_color(COLOR_TEXT);
            kprintf("%-8s", v);
            console_set_color(0x8D8B85);
            kprintf(" %s (%s)\n", d, c);
            console_set_color(COLOR_TEXT);
        }
        kprintf("Değiştirmek için: ayar <ad> <değer>   (kayıt: %s)\n", SETTINGS_FILE);
        return;
    }
    if (argc == 2) {
        char v[32];
        if (settings_get(argv[1], v, sizeof v)) kprintf("%s\n", v);
        else kprintf("ayar: '%s' diye bir ayar yok (liste: ayar)\n", argv[1]);
        return;
    }
    int r = settings_set(argv[1], argv[2]);
    if (r == SETTING_UNKNOWN) { kprintf("ayar: '%s' diye bir ayar yok (liste: ayar)\n", argv[1]); return; }
    if (r == SETTING_INVALID) {
        for (int i = 0; i < settings_count(); i++) {
            const char *k, *v, *d, *c;
            settings_entry(i, &k, &v, &d, &c);
            if (streq(k, argv[1])) kprintf("ayar: '%s' geçersiz; %s için seçenekler: %s\n", argv[2], k, c);
        }
        return;
    }
    kprintf("%s = %s\n", argv[1], argv[2]);
}

static void cmd_usb(int argc, char **argv) {
    (void)argc; (void)argv;
    struct usb_dev_info d[16];
    int n = usb_list(d, 16);
    if (!n) { kprintf("Takılı USB aygıtı yok (ya da xHCI denetleyici bulunamadı)\n"); return; }
    for (int i = 0; i < n; i++)
        kprintf("  denetleyici %d, port %d: %04x:%04x  %s  %s\n", d[i].controller, d[i].port,
                d[i].vendor, d[i].product, d[i].speed,
                d[i].keyboard && d[i].mouse ? "klavye + fare" : d[i].keyboard ? "klavye" :
                d[i].mouse ? "fare" : d[i].hub ? "hub" : "sürücüsü yok");
    uint64_t k, m;
    usb_stats(&k, &m);
    kprintf("  raporlar: klavye %lu, fare %lu\n", k, m);
}

static void cmd_fat(int argc, char **argv) {
    struct fat_info fi;
    fat_get_info(&fi);
    if (!fi.mounted) { kprintf("FAT32 disk bağlı değil (make run ikinci diski anka-fat.img olarak bağlar)\n"); return; }
    if (argc >= 2 && streq(argv[1], "yaz")) {
        int r = fat_sync();
        kprintf(r == 0 ? "Yazıldı\n" : r == -2 ? "Sığmıyor: birim dolu\n" : r == -3 ? "Salt okunur (gerçek disk): yazılmadı\n" : "Disk hatası\n");
        fat_get_info(&fi);
    }
    const struct disk_info *d = disk_get_n(fi.disk);
    console_set_color(COLOR_PROMPT); kprintf("FAT32 birimi (/fat)\n"); console_set_color(COLOR_TEXT);
    kprintf("  etiket      %s%s\n", fi.label[0] ? fi.label : "(yok)", fi.read_only ? "  [salt okunur: gerçek disk]" : "");
    kprintf("  disk        %s (%s %d)\n", d->model, d->bus, d->port);
    kprintf("  boyut       "); print_size((uint64_t)fi.clusters * fi.cluster_bytes);
    kprintf("  (%u bayt küme)\n", fi.cluster_bytes);
    kprintf("  kullanılan  "); print_size(fi.used_clusters * fi.cluster_bytes); kprintf("\n");
    kprintf("  yazma       bu oturumda %lu kez, durum: %s\n", fi.syncs, fi.dirty ? "yazılmamış değişiklik var" : "diskle aynı");
}

// ---- çok çekirdek: asal sayı sayma kıyaslaması ----------------------------------

struct prime_job { uint32_t limit; uint32_t counts[SMP_MAX_CPUS]; uint64_t ticks[SMP_MAX_CPUS]; };

static void count_primes(int cpu, int ncpu, void *arg) {
    struct prime_job *j = arg;
    uint64_t start = timer_ticks();
    uint32_t c = 0;
    // 1000'lik bloklar işlemcilere sırayla dağıtılır: blok k -> işlemci k % ncpu. (Tek tek sayı
    // dağıtmak yanlış olur: ncpu çiftken bazı işlemcilere hep çift sayılar düşer, hiç iş yapmazlar.)
    const uint32_t BLOCK = 1000;
    for (uint32_t b = (uint32_t)cpu * BLOCK; b < j->limit; b += (uint32_t)ncpu * BLOCK) {
        uint32_t end = b + BLOCK < j->limit ? b + BLOCK : j->limit;
        for (uint32_t n = b < 2 ? 2 : b; n < end; n++) {
            bool prime = true;
            for (uint32_t d = 2; d * d <= n; d++) if (n % d == 0) { prime = false; break; }
            if (prime) c++;
        }
    }
    j->counts[cpu] = c;
    j->ticks[cpu] = timer_ticks() - start;
}

static void cmd_cekirdek(int argc, char **argv) {
    int n = smp_cpu_count();
    kprintf("%d işlemci çalışıyor:", n);
    for (int i = 0; i < n; i++) kprintf(" #%d(APIC %u)%s", i, smp_lapic_id(i), i == 0 ? "[BSP]" : "");
    kprintf("\n");
    if (argc < 2 || !streq(argv[1], "test")) {
        // Son 1 saniyedeki doluluk: her işlemcinin "boşta olmayan" tick oranı
        struct cpu_stats a[SMP_MAX_CPUS], b[SMP_MAX_CPUS];
        for (int i = 0; i < n; i++) sched_cpu_stats(i, &a[i]);
        task_sleep_ms(1000);
        for (int i = 0; i < n; i++) {
            sched_cpu_stats(i, &b[i]);
            uint64_t dt = b[i].ticks - a[i].ticks, db = b[i].busy - a[i].busy;
            int pct = dt ? (int)(db * 100 / dt) : 0;
            kprintf("  #%d  %3d%%  ", i, pct);
            console_set_color(pct > 50 ? COLOR_PROMPT : COLOR_DIM);
            for (int k = 0; k < 20; k++) kprintf(k < pct / 5 ? "#" : ".");
            console_set_color(COLOR_TEXT);
            kprintf("  şu an: %s (#%lu), %lu görev geçişi\n", b[i].task, b[i].task_id, b[i].switches);
        }
        console_set_color(COLOR_DIM);
        kprintf("Kıyaslama: cekirdek test [sınır]  (asal sayıları önce 1, sonra %d işlemciyle sayar)\n", n);
        console_set_color(COLOR_TEXT);
        return;
    }
    uint32_t limit = 2000000;
    if (argc >= 3) { limit = 0; for (const char *p = argv[2]; *p >= '0' && *p <= '9'; p++) limit = limit * 10 + (uint32_t)(*p - '0'); }
    static struct prime_job j;
    j.limit = limit;

    uint64_t t0 = timer_ticks();
    count_primes(0, 1, &j);
    uint64_t one = timer_ticks() - t0;
    uint32_t c1 = j.counts[0];
    kprintf("  1 işlemci : %u asal (%u'e kadar), %lu ms\n", c1, limit, one * 1000 / TIMER_HZ);

    if (n > 1) {
        for (int i = 0; i < SMP_MAX_CPUS; i++) j.counts[i] = 0;
        t0 = timer_ticks();
        smp_run(count_primes, &j);
        uint64_t all = timer_ticks() - t0;
        uint32_t sum = 0;
        for (int i = 0; i < n; i++) sum += j.counts[i];
        kprintf("  %d işlemci : %u asal, %lu ms  ->  %lu.%lux hızlanma%s\n", n, sum, all * 1000 / TIMER_HZ,
                all ? one / all : 0, all ? (one * 10 / all) % 10 : 0, sum == c1 ? "" : "  (SONUÇ FARKLI!)");
        for (int i = 0; i < n; i++)
            kprintf("    #%d: %u asal, %lu ms\n", i, j.counts[i], j.ticks[i] * 1000 / TIMER_HZ);
    }
}

static void cmd_lspci(int argc, char **argv) {
    (void)argc; (void)argv;
    for (int i = 0; i < pci_count(); i++) {
        const struct pci_device *d = pci_get(i);
        kprintf("  %02x:%02x.%u  %04x:%04x  ", d->bus, d->dev, d->func, d->vendor, d->device);
        console_set_color(COLOR_DIM);
        kprintf("[%02x%02x]  ", d->class_code, d->subclass);
        console_set_color(COLOR_TEXT);
        kprintf("%s\n", pci_class_name(d->class_code, d->subclass));
    }
}

static void cmd_shutdown(int argc, char **argv) {
    (void)argc; (void)argv;
    sync_before_exit();
    kprintf("Kapatılıyor...\n");
    irq_disable();
    outw(0x604, 0x2000);    // QEMU (q35/ICH9 ACPI PM1a_CNT): S5 uyku = kapat
    outw(0xB004, 0x2000);   // eski QEMU/Bochs
    kprintf("Kapatılamadı; bilgisayarı elle kapatabilirsin.\n");
    for (;;) __asm__ volatile ("hlt");
}

// ---- ağ komutları ---------------------------------------------------------------

static bool net_ready(void) {
    if (net_cfg.configured) return true;
    kprintf(net_cfg.up ? "Ağ yapılandırılmamış (DHCP cevap vermedi). Tekrar dene: ag yenile\n"
                       : "Ağ kartı bulunamadı ya da bağlantı yok\n");
    return false;
}

static void cmd_ag(int argc, char **argv) {
    if (argc >= 2 && streq(argv[1], "yenile")) {
        kprintf("DHCP ile adres isteniyor... ");
        kprintf(dhcp_configure(4000) ? "tamam\n" : "cevap yok\n");
    }
    if (!net_cfg.nic_name[0]) { kprintf("Ağ kartı yok\n"); return; }
    char ip[16], mask[16], gw[16], dns[16];
    net_format_ip(net_cfg.ip, ip);
    net_format_ip(net_cfg.mask, mask);
    net_format_ip(net_cfg.gateway, gw);
    net_format_ip(net_cfg.dns, dns);
    const uint8_t *m = net_cfg.mac;
    console_set_color(COLOR_PROMPT); kprintf("Ağ kartı\n"); console_set_color(COLOR_TEXT);
    kprintf("  model       %s\n", net_cfg.nic_name);
    kprintf("  MAC         %02x:%02x:%02x:%02x:%02x:%02x\n", m[0], m[1], m[2], m[3], m[4], m[5]);
    kprintf("  bağlantı    %s\n", net_cfg.up ? "var" : "yok");
    console_set_color(COLOR_PROMPT); kprintf("IPv4 (DHCP)\n"); console_set_color(COLOR_TEXT);
    if (net_cfg.configured) {
        kprintf("  adres       %s / %s\n", ip, mask);
        kprintf("  ağ geçidi   %s\n", gw);
        kprintf("  DNS         %s\n", dns);
    } else {
        kprintf("  yapılandırılmamış\n");
    }
    kprintf("  paketler    %lu alındı (%lu KiB), %lu gönderildi (%lu KiB), %lu düşürüldü\n",
            net_cfg.rx_packets, net_cfg.rx_bytes >> 10, net_cfg.tx_packets, net_cfg.tx_bytes >> 10,
            net_cfg.rx_dropped);
}

static void cmd_ping(int argc, char **argv) {
    if (argc < 2) { kprintf("Kullanım: ping adres|alan_adı [sayı]\n"); return; }
    if (!net_ready()) return;
    ip4_t dst;
    if (!net_lookup(argv[1], &dst)) { kprintf("ping: %s çözülemedi\n", argv[1]); return; }
    int count = 4;
    if (argc >= 3) { count = 0; for (const char *p = argv[2]; *p >= '0' && *p <= '9'; p++) count = count * 10 + (*p - '0'); }
    char ip[16];
    net_format_ip(dst, ip);
    kprintf("%s (%s) adresine ping atılıyor (durdurmak için Ctrl+C)\n", argv[1], ip);
    keyboard_take_ctrl_c();
    int ok = 0, sent = 0;
    int64_t total = 0;
    for (int i = 1; i <= count; i++) {
        if (keyboard_take_ctrl_c() || task_current()->kill_requested) { keyboard_flush(); kprintf("^C\n"); break; }
        sent++;
        int64_t ms = icmp_ping(dst, (uint16_t)i, 2000);
        if (ms >= 0) { kprintf("  %s: sıra=%d süre=%ld ms\n", ip, i, ms); ok++; total += ms; }
        else kprintf("  sıra=%d: zaman aşımı\n", i);
        if (i < count) task_sleep_ms(1000);
    }
    kprintf("%d gönderildi, %d yanıt", sent, ok);
    if (ok) kprintf(", ortalama %ld ms", total / ok);
    kprintf("\n");
}

static void cmd_dns(int argc, char **argv) {
    if (argc < 2) { kprintf("Kullanım: dns alan_adı\n"); return; }
    if (!net_ready()) return;
    ip4_t ip;
    uint64_t start = timer_ticks();
    if (!dns_resolve(argv[1], &ip, 3000)) { kprintf("%s: çözülemedi\n", argv[1]); return; }
    char s[16];
    net_format_ip(ip, s);
    kprintf("%s -> %s  (%lu ms)\n", argv[1], s, (timer_ticks() - start) * 1000 / TIMER_HZ);
}

// "http://host[:port][/yol]" ayrıştırır
static bool parse_url(const char *url, char *host, size_t hsize, uint16_t *port, const char **path) {
    if (url[0] == 'h' && url[1] == 't' && url[2] == 't' && url[3] == 'p' && url[4] == ':' && url[5] == '/' && url[6] == '/')
        url += 7;
    else if (url[4] == 's' && url[5] == ':') return false;           // https desteklenmiyor
    size_t n = 0;
    while (*url && *url != ':' && *url != '/' && n < hsize - 1) host[n++] = *url++;
    host[n] = '\0';
    *port = 80;
    if (*url == ':') {
        uint32_t p = 0;
        for (url++; *url >= '0' && *url <= '9'; url++) p = p * 10 + (uint32_t)(*url - '0');
        if (!p || p > 65535) return false;
        *port = (uint16_t)p;
    }
    *path = *url == '/' ? url : "/";
    return n > 0;
}

static void cmd_getir(int argc, char **argv) {
    if (argc < 2) { kprintf("Kullanım: getir http://adres[:port]/yol [kaydedilecek_dosya]\n"); return; }
    if (!net_ready()) return;
    char host[128];
    uint16_t port;
    const char *path;
    if (!parse_url(argv[1], host, sizeof host, &port, &path)) { kprintf("getir: geçersiz adres (sadece http://)\n"); return; }
    ip4_t ip;
    if (!net_lookup(host, &ip)) { kprintf("getir: %s çözülemedi\n", host); return; }
    char ips[16];
    net_format_ip(ip, ips);
    kprintf("%s (%s:%u) bağlanılıyor... ", host, ips, port);
    uint64_t start = timer_ticks();
    struct tcp_conn *c = tcp_connect(ip, port, 5000);
    if (!c) { kprintf("bağlanılamadı\n"); return; }
    kprintf("bağlandı\n");
    char req[512];
    int rl = ksnprintf(req, sizeof req, "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: AnkaOS/%s\r\n"
                       "Connection: close\r\n\r\n", path, host, ANKAOS_VERSION);
    if (!tcp_send(c, req, (size_t)rl)) { kprintf("istek gönderilemedi\n"); tcp_close(c); return; }

    // Cevabı topla (en fazla 1 MiB)
    size_t cap = 1 << 20, len = 0;
    uint8_t *resp = kmalloc(cap);
    if (!resp) { tcp_close(c); return; }
    int64_t r;
    while (len < cap && (r = tcp_recv(c, resp + len, cap - len, 10000)) > 0) len += (size_t)r;
    tcp_close(c);
    uint64_t ms = (timer_ticks() - start) * 1000 / TIMER_HZ;

    // Başlık / gövde ayrımı
    size_t body = 0;
    for (size_t i = 0; i + 3 < len; i++)
        if (resp[i] == '\r' && resp[i + 1] == '\n' && resp[i + 2] == '\r' && resp[i + 3] == '\n') { body = i + 4; break; }
    size_t status_end = 0;
    while (status_end < len && resp[status_end] != '\r') status_end++;
    char status[128];
    size_t sl = status_end < sizeof status - 1 ? status_end : sizeof status - 1;
    for (size_t i = 0; i < sl; i++) status[i] = (char)resp[i];
    status[sl] = '\0';
    console_set_color(COLOR_PROMPT);
    kprintf("%s", status);
    console_set_color(COLOR_DIM);
    kprintf("  (%lu bayt gövde, %lu ms)\n", body ? len - body : 0, ms);
    console_set_color(COLOR_TEXT);

    if (argc >= 3 && body) {
        struct vnode *f;
        int e = vfs_create(cwd, argv[2], &f);
        if (e == VFS_OK) e = vfs_write(f, resp + body, len - body, false);
        if (e == VFS_OK) kprintf("%s dosyasına kaydedildi\n", argv[2]);
        else fs_error("getir", argv[2], e);
    } else if (body) {
        size_t show = len - body < 2000 ? len - body : 2000;
        char *txt = kmalloc(show + 1);
        if (txt) {
            for (size_t i = 0; i < show; i++) txt[i] = resp[body + i] ? (char)resp[body + i] : ' ';
            txt[show] = '\0';
            kputs(txt);
            if (show && txt[show - 1] != '\n') kprintf("\n");
            if (show < len - body) { console_set_color(COLOR_DIM); kprintf("... (%lu bayt daha; kaydetmek için dosya adı ver)\n", len - body - show); console_set_color(COLOR_TEXT); }
            kfree(txt);
        }
    }
    kfree(resp);
}

static void cmd_reboot(int argc, char **argv) {
    (void)argc; (void)argv;
    sync_before_exit();
    kprintf("Yeniden başlatılıyor...\n");
    irq_disable();
    while (inb(0x64) & 2) { }   // 8042 giriş tamponu boşalsın
    outb(0x64, 0xFE);           // CPU reset hattını tetikle
    for (;;) __asm__ volatile ("hlt");
}

static void cmd_crash(int argc, char **argv) {
    (void)argc; (void)argv;
    kprintf("Kasıtlı page fault tetikleniyor...\n");
    *(volatile uint64_t *)0xdeadbeef000ULL = 42;
}

struct command {
    const char *name;
    const char *help;
    void (*fn)(int argc, char **argv);
};

static const struct command commands[] = {
    { "help",    "komutları listeler",                 cmd_help },
    { "clear",   "ekranı temizler (Ctrl+L)",           cmd_clear },
    { "echo",    "yazılanı ekrana basar",              cmd_echo },
    { "uptime",  "açılıştan beri geçen süre",          cmd_uptime },
    { "sleep",   "verilen milisaniye kadar bekler",    cmd_sleep },
    { "layout",  "klavye düzeni: layout [tr|us]",      cmd_layout },
    { "history", "komut geçmişi (yukarı/aşağı ok)",    cmd_history },
    { "mark",    "Mark (ANKA) ile konuş: mark [soru]",  cmd_mark },
    { "mem",     "bellek kullanımı: mem [ham]",         cmd_mem },
    { "memtest", "kmalloc/kfree stres testi",          cmd_memtest },
    { "ls",      "dizin içeriği: ls [yol]",            cmd_ls },
    { "cd",      "dizin değiştir: cd [yol]",           cmd_cd },
    { "pwd",     "bulunduğun dizin",                   cmd_pwd },
    { "cat",     "dosya içeriğini göster",             cmd_cat },
    { "tree",    "dizin ağacı: tree [yol]",            cmd_tree },
    { "mkdir",   "dizin oluştur: mkdir [-p] yol",      cmd_mkdir },
    { "touch",   "boş dosya oluştur",                  cmd_touch },
    { "cp",      "dosya kopyala: cp kaynak hedef",     cmd_cp },
    { "rm",      "sil: rm [-r] yol",                   cmd_rm },
    { "open",    "pencere aç: open sistem|hakkinda",   cmd_open },
    { "ps",      "çalışan görevler",                   cmd_ps },
    { "demo",    "demo görevi: demo [yogun]",          cmd_demo },
    { "kill",    "görevi sonlandır: kill <id>",         cmd_kill },
    { "windows", "açık pencereleri listeler",          cmd_windows },
    { "sync",    "dosyaları şimdi diske yaz",          cmd_sync },
    { "disk",    "disk bilgisi: disk [sifirla]",       cmd_disk },
    { "lspci",   "PCI cihazları",                      cmd_lspci },
    { "cekirdek","işlemciler: cekirdek [test [sınır]]", cmd_cekirdek },
    { "fat",     "FAT32 disk (/fat): fat [yaz]",       cmd_fat },
    { "usb",     "takılı USB aygıtları",               cmd_usb },
    { "ayar",    "ayarlar: ayar [ad [değer]]",         cmd_ayar },
    { "ses",     "ses: ses [test|bip|0-100|sustur]",   cmd_ses },
    { "ag",      "ağ durumu: ag [yenile]",             cmd_ag },
    { "ping",    "ping adres|alan_adı [sayı]",         cmd_ping },
    { "bildir",  "bildirim göster: bildir metin",      cmd_bildir },
    { "dns",     "alan adı çöz: dns alan_adı",         cmd_dns },
    { "getir",   "HTTP GET: getir http://... [dosya]", cmd_getir },
    { "about",   "AnkaOS hakkında",                    cmd_about },
    { "crash",   "kasıtlı kernel panic (test)",        cmd_crash },
    { "reboot",  "bilgisayarı yeniden başlatır",       cmd_reboot },
    { "kapat",   "kaydedip bilgisayarı kapatır",       cmd_shutdown },
};
#define NUM_COMMANDS (sizeof(commands) / sizeof(commands[0]))

static void cmd_help(int argc, char **argv) {
    (void)argc; (void)argv;
    for (size_t i = 0; i < NUM_COMMANDS; i++) {
        console_set_color(COLOR_PROMPT);
        kprintf("  %-9s", commands[i].name);
        console_set_color(COLOR_TEXT);
        kprintf("%s\n", commands[i].help);
    }
}

bool shell_kernel_command(int argc, char **argv) {
    if (!cwd) cwd = vfs_root();
    for (size_t i = 0; i < NUM_COMMANDS; i++) {
        if (streq(argv[0], commands[i].name)) {
            commands[i].fn(argc, argv);
            return true;
        }
    }
    return false;
}

int shell_kernel_command_list(char *buf, int size) {
    int n = 0;
    for (size_t i = 0; i < NUM_COMMANDS && n < size - 1; i++)
        n += ksnprintf(buf + n, (size_t)(size - n), "%s\t%s\n", commands[i].name, commands[i].help);
    if (n >= size) n = size - 1;
    buf[n] = '\0';
    return n;
}

// ---- çalıştırma --------------------------------------------------------------

// Programı ayrı bir süreçte (ring 3) başlatır ve bitmesini bekler. Ctrl+C programı durdurur.
static void run_program(const char *path, int argc, char **argv) {
    struct proc_status st = { 0 };
    const char *err = NULL;
    keyboard_take_ctrl_c();     // eski bayrağı temizle
    struct task *t = process_spawn(path, argc, argv, cwd, &st, &err, NULL, -1, -1);
    if (!t) {
        console_set_color(COLOR_ERR);
        kprintf("%s: %s\n", argv[0], err);
        console_set_color(COLOR_TEXT);
        return;
    }
    uint64_t id = t->id;        // t, program bitince serbest bırakılır: sonra kullanma
    bool interrupted = false;
    while (!st.done) {
        if (!interrupted && keyboard_take_ctrl_c()) {
            interrupted = true;
            task_kill(id);
        }
        task_sleep_ms(10);
    }
    keyboard_flush();           // programın okumadığı tuşlar shell'e kalmasın
    console_set_color(COLOR_TEXT);
    if (interrupted) kprintf("^C\n");
    if (st.code != 0) {
        console_set_color(COLOR_DIM);
        kprintf("[%s çıkış kodu %d]\n", argv[0], st.code);
        console_set_color(COLOR_TEXT);
    }
}

static void execute(void) {
    // Satırı UTF-8'e çevir ve boşluklardan böl
    static char buf[LINE_MAX * 3 + 1];
    line_to_utf8(buf);

    char *argv[MAX_ARGS];
    int argc = 0;
    char *p = buf;
    while (*p && argc < MAX_ARGS) {
        while (*p == ' ') *p++ = '\0';
        if (!*p) break;
        argv[argc++] = p;
        while (*p && *p != ' ') p++;
    }
    if (argc == 0) return;

    for (size_t i = 0; i < NUM_COMMANDS; i++) {
        if (streq(argv[0], commands[i].name)) {
            commands[i].fn(argc, argv);
            return;
        }
    }
    // Yerleşik değil: /bin altında (ya da verilen yolda) bir program mı?
    char path[VFS_PATH_MAX];
    bool has_slash = false;
    for (const char *p = argv[0]; *p; p++) if (*p == '/') has_slash = true;
    ksnprintf(path, sizeof path, has_slash ? "%s" : "/bin/%s", argv[0]);
    struct vnode *prog;
    if (vfs_resolve(cwd, path, &prog) == VFS_OK && prog->type == VFS_FILE) {
        run_program(path, argc, argv);
        return;
    }

    console_set_color(COLOR_ERR);
    kprintf("Bilinmeyen komut: %s", argv[0]);
    console_set_color(COLOR_TEXT);
    kprintf(" (komutlar için: help, programlar için: ls /bin)\n");
}

static void add_history(void) {
    if (line_len == 0) return;
    if (history_count == HISTORY_SIZE) {
        for (int i = 1; i < HISTORY_SIZE; i++) {
            history_len[i - 1] = history_len[i];
            for (size_t j = 0; j < history_len[i]; j++) history[i - 1][j] = history[i][j];
        }
        history_count--;
    }
    for (size_t j = 0; j < line_len; j++) history[history_count][j] = line[j];
    history_len[history_count++] = line_len;
}

// İmleç yanıp sönerken tuş bekle
static uint32_t wait_key(void) {
    bool on = true;
    uint64_t next_blink = timer_ticks() + TIMER_HZ / 2;
    console_set_cursor(true);
    for (;;) {
        if (keyboard_has_key()) {
            if (ui_terminal_focused()) break;
            if (!uwin_focused_takes_keys()) keyboard_getkey(); // program penceresinin tuşlarına dokunma
        }
        if (timer_ticks() >= next_blink) {
            on = !on;
            console_set_cursor(on);
            next_blink = timer_ticks() + TIMER_HZ / 2;
        }
        cpu_idle();   // diğer görevlere CPU'yu bırak (UI görevi ekranı günceller)
    }
    console_set_cursor(true);
    return keyboard_getkey();
}

// Bir satır okur (düzenleme + geçmiş). Ctrl+C ile iptal edilirse false döner.
static bool read_line(void (*prompt_fn)(void)) {
    prompt_fn();
    line_len = 0;
    int hist_pos = history_count;

    for (;;) {
        uint32_t key = wait_key();

        if (key == '\n') {
            kprintf("\n");
            return true;
        } else if (key == '\b') {
            if (line_len > 0) { line_len--; console_putc('\b'); }
        } else if (key == 3) {              // Ctrl+C: satırı iptal et
            kprintf("^C\n");
            line_len = 0;
            return false;
        } else if (key == 12) {             // Ctrl+L: ekranı temizle, satırı koru
            console_clear();
            prompt_fn();
            for (size_t i = 0; i < line_len; i++) console_putc(line[i]);
        } else if (key == KEY_UP) {
            if (hist_pos > 0) { hist_pos--; set_line(history[hist_pos], history_len[hist_pos]); }
        } else if (key == KEY_DOWN) {
            if (hist_pos < history_count - 1) {
                hist_pos++;
                set_line(history[hist_pos], history_len[hist_pos]);
            } else if (hist_pos == history_count - 1) {
                hist_pos = history_count;
                set_line(NULL, 0);
            }
        } else if (key == '\t' || key == 27 || key >= 0xE000 || key < 32) {
            // şimdilik yok say (tab tamamlama vb. ileride)
        } else if (line_len < LINE_MAX - 1) {
            line[line_len++] = key;
            echo_codepoint(key);
        }
    }
}

void shell_run(void) {
    cwd = vfs_root();
    kprintf("Komutlar için ");
    console_set_color(COLOR_PROMPT);
    kprintf("help");
    console_set_color(COLOR_TEXT);
    kprintf(", Mark ile konuşmak için ");
    console_set_color(COLOR_MARK);
    kprintf("mark");
    console_set_color(COLOR_TEXT);
    kprintf(" yaz.\n\n");

    for (;;) {
        if (!read_line(prompt)) continue;
        add_history();
        execute();
    }
}
