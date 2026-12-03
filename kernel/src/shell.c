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
    while (!keyboard_has_key()) {
        if (timer_ticks() >= next_blink) {
            on = !on;
            console_set_cursor(on);
            next_blink = timer_ticks() + TIMER_HZ / 2;
        }
        ui_poll();
        cpu_idle();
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
