#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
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
#include "ui.h"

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
    ui_init();

    console_set_color(UI_COLOR_ANKA);
    kprintf("AnkaOS v%s\n", ANKAOS_VERSION);
    console_set_color(UI_COLOR_TEXT);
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
    bool mouse = ui_mouse_init();
    irq_enable();
    timer_sleep_ms(10); // timer gerçekten tıklıyor mu?
    klog_ok("PIT timer: %u Hz, %lu tick sayıldı", TIMER_HZ, timer_ticks());
    klog_ok("PS/2 klavye hazır (düzen: Türkçe Q)");
    if (mouse) klog_ok("PS/2 fare hazır (pencereyi başlık çubuğundan sürükleyebilirsin)");
    else klog_warn("PS/2 fare bulunamadı");

    ai_init();
    if (ai_available()) klog_ok("Mark AI köprüsü bağlı (COM2)");
    else klog_warn("Mark AI köprüsü yok (make run-ai ile başlat)");

    trigger_test_exception();

    kprintf("\n");
    shell_run();
}
