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

#define LINE_MAX     200
#define HISTORY_SIZE 16
#define MAX_ARGS     16

#define COLOR_PROMPT 0xF48C06
#define COLOR_TEXT   0xE0DED4
#define COLOR_DIM    0x8D8B85
#define COLOR_ERR    0xEF476F
#define COLOR_MARK   0x4CC9F0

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

static void prompt(void) {
    console_set_color(COLOR_PROMPT);
    kprintf("anka");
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

static void cmd_echo(int argc, char **argv) {
    for (int i = 1; i < argc; i++) kprintf("%s%s", argv[i], i + 1 < argc ? " " : "");
    kprintf("\n");
}

static void cmd_uptime(int argc, char **argv) {
    (void)argc; (void)argv;
    uint64_t ms = timer_ticks() * 1000 / TIMER_HZ;
    uint64_t s = ms / 1000;
    kprintf("Açık kalma süresi: %lu sa %lu dk %lu sn (%lu ms)\n", s / 3600, (s / 60) % 60, s % 60, ms);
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
    if (argc >= 2 && streq(argv[1], "tr")) keyboard_set_layout(KBD_LAYOUT_TR_Q);
    else if (argc >= 2 && streq(argv[1], "us")) keyboard_set_layout(KBD_LAYOUT_US);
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
    (void)argc; (void)argv;
    struct pmm_stats p;
    struct heap_stats h;
    pmm_get_stats(&p);
    heap_get_stats(&h);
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

static void cmd_ps(int argc, char **argv) {
    (void)argc; (void)argv;
    static const char *states[] = { "hazır", "çalışıyor", "uyuyor", "bitti" };
    struct task_info t[32];
    int n = sched_list(t, 32);
    uint64_t now = timer_ticks();
    console_set_color(COLOR_DIM);
    kprintf("  %-4s %-12s %-10s %10s %6s\n", "ID", "AD", "DURUM", "CPU (ms)", "CPU %");
    console_set_color(COLOR_TEXT);
    for (int i = 0; i < n; i++) {
        uint64_t life = now - t[i].created_tick;
        uint64_t pct = life ? t[i].cpu_ticks * 100 / life : 0;
        kprintf("  %-4lu %-12s %-10s %10lu %5lu%%\n", t[i].id, t[i].name, states[t[i].state],
                t[i].cpu_ticks * 1000 / TIMER_HZ, pct);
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

static void cmd_reboot(int argc, char **argv) {
    (void)argc; (void)argv;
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
    { "mem",     "bellek kullanımı",                   cmd_mem },
    { "memtest", "kmalloc/kfree stres testi",          cmd_memtest },
    { "open",    "pencere aç: open sistem|hakkinda",   cmd_open },
    { "ps",      "çalışan görevler",                   cmd_ps },
    { "demo",    "demo görevi: demo [yogun]",          cmd_demo },
    { "kill",    "görevi sonlandır: kill <id>",         cmd_kill },
    { "windows", "açık pencereleri listeler",          cmd_windows },
    { "about",   "AnkaOS hakkında",                    cmd_about },
    { "crash",   "kasıtlı kernel panic (test)",        cmd_crash },
    { "reboot",  "bilgisayarı yeniden başlatır",       cmd_reboot },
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

// ---- çalıştırma --------------------------------------------------------------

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
    console_set_color(COLOR_ERR);
    kprintf("Bilinmeyen komut: %s", argv[0]);
    console_set_color(COLOR_TEXT);
    kprintf(" (komutlar için: help)\n");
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
            keyboard_getkey(); // odak başka pencerede: tuş terminale gitmez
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
