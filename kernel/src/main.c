#include <stdint.h>
#include <stddef.h>
#include <limine.h>
#include "io.h"
#include "serial.h"
#include "gdt.h"
#include "idt.h"
#include "gfx.h"
#include "font.h"
#include "console.h"
#include "kprintf.h"
#include "irq.h"
#include "timer.h"
#include "keyboard.h"
#include "shell.h"
#include "ai.h"

#define ANKAOS_VERSION "0.1"

// ---- Limine istekleri --------------------------------------------------------
// Bootloader bu yapıları kernel imajında bulur ve "response" alanlarını doldurur.

__attribute__((used, section(".limine_requests")))
static volatile uint64_t limine_base_revision[] = LIMINE_BASE_REVISION(6);

__attribute__((used, section(".limine_requests")))
static volatile struct limine_framebuffer_request framebuffer_request = {
    .id = LIMINE_FRAMEBUFFER_REQUEST_ID,
    .revision = 0,
};

__attribute__((used, section(".limine_requests_start")))
static volatile uint64_t limine_requests_start_marker[] = LIMINE_REQUESTS_START_MARKER;

__attribute__((used, section(".limine_requests_end")))
static volatile uint64_t limine_requests_end_marker[] = LIMINE_REQUESTS_END_MARKER;

// ---- Masaüstü ----------------------------------------------------------------

#define COLOR_SKY_TOP    0x1B1F3B
#define COLOR_SKY_BOTTOM 0xE85D04
#define COLOR_BAR        0x14151F
#define COLOR_ANKA       0xF48C06
#define COLOR_TITLE      0x2B2D42
#define COLOR_TERM_BG    0x1A1B26
#define COLOR_TERM_FG    0xE0DED4
#define TOPBAR_H 28
#define TITLE_H  28

static void draw_window_frame(int64_t x, int64_t y, int64_t w, int64_t h, const char *title) {
    gfx_fill_rect(x + 6, y + 6, w, h, 0x101018);            // gölge
    gfx_fill_rect(x, y, w, h, COLOR_TERM_BG);               // gövde
    gfx_fill_rect(x, y, w, TITLE_H, COLOR_TITLE);           // başlık çubuğu
    gfx_fill_rect(x + 10, y + 9, 10, 10, 0xEF476F);         // kapat
    gfx_fill_rect(x + 26, y + 9, 10, 10, 0xFFD166);         // küçült
    gfx_fill_rect(x + 42, y + 9, 10, 10, 0x06D6A0);         // büyüt

    int64_t tw = 0;
    for (const char *p = title; *p; ) { utf8_next(&p); tw += FONT_WIDTH; }
    gfx_draw_text(x + (w - tw) / 2, y + (TITLE_H - FONT_HEIGHT) / 2, title, 0xC9C7BE, GFX_TRANSPARENT);
}

static void draw_desktop(void) {
    uint32_t w = gfx_width(), h = gfx_height();

    for (uint32_t y = 0; y < h; y++)
        gfx_fill_rect(0, y, w, 1, gfx_lerp(COLOR_SKY_TOP, COLOR_SKY_BOTTOM, y, h));

    gfx_fill_rect(0, 0, w, TOPBAR_H, COLOR_BAR);
    int64_t ty = (TOPBAR_H - FONT_HEIGHT) / 2;
    int64_t tx = 12 + gfx_draw_text(12, ty, "AnkaOS", COLOR_ANKA, GFX_TRANSPARENT);
    gfx_draw_text(tx + 8, ty, "v" ANKAOS_VERSION, 0x8D8B85, GFX_TRANSPARENT);
}

static void open_terminal(void) {
    uint32_t sw = gfx_width(), sh = gfx_height();
    int64_t w = sw * 3 / 4, h = (sh - TOPBAR_H) * 3 / 4;
    int64_t x = (sw - w) / 2, y = TOPBAR_H + (sh - TOPBAR_H - h) / 2;
    draw_window_frame(x, y, w, h, "Terminal");

    const int pad = 10;
    console_init(x + pad, y + TITLE_H + pad, w - 2 * pad, h - TITLE_H - 2 * pad,
                 COLOR_TERM_FG, COLOR_TERM_BG);
}

// Kernel panic'te üst çubuğu kırmızıya boyar (ayrıntılar terminalde ve seri portta).
void panic_screen(void) {
    if (!gfx_ready()) return;
    gfx_fill_rect(0, 0, gfx_width(), TOPBAR_H, 0xC1121F);
    gfx_draw_text(12, (TOPBAR_H - FONT_HEIGHT) / 2,
                  "KERNEL PANIC: sistem durduruldu, ayrıntılar terminalde",
                  0xFFFFFF, GFX_TRANSPARENT);
}

// ---- Test kancaları (make TEST=pf|gp|de) -------------------------------------

static void trigger_test_exception(void) {
#if defined(ANKA_TEST_pf)
    klog_warn("TEST: page fault tetikleniyor");
    *(volatile uint64_t *)0xdeadbeef000ULL = 42;
#elif defined(ANKA_TEST_gp)
    klog_warn("TEST: general protection tetikleniyor");
    __asm__ volatile ("movw $0x1234, %%ax; movw %%ax, %%ds" : : : "rax");
#elif defined(ANKA_TEST_de)
    klog_warn("TEST: sıfıra bölme tetikleniyor");
    // C'deki 1/x'i GCC bölme komutu olmadan hesaplayabiliyor; doğrudan "div" kullanıyoruz.
    __asm__ volatile ("xorl %%ecx, %%ecx; movl $1, %%eax; xorl %%edx, %%edx; divl %%ecx"
                      : : : "rax", "rcx", "rdx");
#elif defined(ANKA_TEST_console)
    kprintf("[%d] [%5d] [%-5d|] [%05d] [%u] [%x] [%X] [%08x] [%s] [%-6s|] [%c] [%%] [%p]\n",
            -42, 42, 42, -42, 4000000000u, 0xbeef, 0xbeef, 0xff, "anka", "os", 'Z', (void *)0x1000);
    kprintf("[%ld] [%lu] [%llx] [%zu]\n", -9000000000L, 18446744073709551615UL, 0x123456789abcULL, (size_t)7);
    for (int i = 1; i <= 60; i++)
        kprintf("kaydirma testi satir %d\n", i);
#endif
}

// ---- Giriş noktası -----------------------------------------------------------

void kmain(void) {
    serial_init();

    if (!LIMINE_BASE_REVISION_SUPPORTED(limine_base_revision)) {
        kprintf("AnkaOS: Limine base revision desteklenmiyor\n");
        hcf();
    }
    if (framebuffer_request.response == NULL || framebuffer_request.response->framebuffer_count < 1) {
        kprintf("AnkaOS: framebuffer yok\n");
        hcf();
    }

    struct limine_framebuffer *fb = framebuffer_request.response->framebuffers[0];
    gfx_init(fb);
    draw_desktop();
    open_terminal();

    console_set_color(COLOR_ANKA);
    kprintf("AnkaOS v%s\n", ANKAOS_VERSION);
    console_set_color(COLOR_TERM_FG);
    kprintf("Sıfırdan yazılmış bir x86_64 işletim sistemi.\n\n");

    klog_ok("Framebuffer: %lux%lu, %u bpp", fb->width, fb->height, fb->bpp);

    gdt_init();
    klog_ok("GDT + TSS yüklendi");

    idt_init();
    __asm__ volatile ("int3"); // öz-test: yakalanıp buraya dönebilmeli
    klog_ok("IDT yüklendi, int3 öz-testi geçti");

    pic_init();
    klog_ok("PIC yeniden eşlendi (IRQ 0-15 -> vektör 32-47)");

    timer_init();
    keyboard_init();
    irq_enable();
    timer_sleep_ms(10); // timer gerçekten tıklıyor mu?
    klog_ok("PIT timer: %u Hz, %lu tick sayıldı", TIMER_HZ, timer_ticks());
    klog_ok("PS/2 klavye hazır (düzen: Türkçe Q)");

    ai_init();
    if (ai_available()) klog_ok("Mark AI köprüsü bağlı (COM2)");
    else klog_warn("Mark AI köprüsü yok (make run-ai ile başlat)");

    trigger_test_exception();

    kprintf("\n");
    shell_run();
}
