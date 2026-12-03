#include <stdint.h>
#include <stddef.h>
#include <limine.h>
#include "io.h"
#include "serial.h"
#include "gdt.h"
#include "idt.h"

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

// ---- Basit grafik ------------------------------------------------------------

static struct limine_framebuffer *fb;

static inline void put_pixel(uint64_t x, uint64_t y, uint32_t color) {
    if (x >= fb->width || y >= fb->height) return;
    volatile uint32_t *row = (volatile uint32_t *)((uint8_t *)fb->address + y * fb->pitch);
    row[x] = color;
}

static void fill_rect(uint64_t x, uint64_t y, uint64_t w, uint64_t h, uint32_t color) {
    for (uint64_t j = y; j < y + h; j++)
        for (uint64_t i = x; i < x + w; i++)
            put_pixel(i, j, color);
}

static uint32_t lerp_color(uint32_t a, uint32_t b, uint64_t t, uint64_t max) {
    uint32_t r = (uint32_t)((((a >> 16) & 0xFF) * (max - t) + ((b >> 16) & 0xFF) * t) / max);
    uint32_t g = (uint32_t)((((a >> 8) & 0xFF) * (max - t) + ((b >> 8) & 0xFF) * t) / max);
    uint32_t bl = (uint32_t)(((a & 0xFF) * (max - t) + (b & 0xFF) * t) / max);
    return (r << 16) | (g << 8) | bl;
}

// Şimdilik sadece "ANKAOS" yazabilen 5x7'lik minik font. Sonraki adımda gerçek font gelecek.
static const uint8_t glyph_A[7] = {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11};
static const uint8_t glyph_N[7] = {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11};
static const uint8_t glyph_K[7] = {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11};
static const uint8_t glyph_O[7] = {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E};
static const uint8_t glyph_S[7] = {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E};

static const uint8_t *glyph_for(char c) {
    switch (c) {
        case 'A': return glyph_A;
        case 'N': return glyph_N;
        case 'K': return glyph_K;
        case 'O': return glyph_O;
        case 'S': return glyph_S;
        default:  return NULL;
    }
}

static void draw_text(const char *s, uint64_t x, uint64_t y, uint64_t scale, uint32_t color) {
    for (; *s; s++, x += 6 * scale) {
        const uint8_t *g = glyph_for(*s);
        if (!g) continue;
        for (int row = 0; row < 7; row++)
            for (int col = 0; col < 5; col++)
                if (g[row] & (0x10 >> col))
                    fill_rect(x + col * scale, y + row * scale, scale, scale, color);
    }
}

static void draw_window(uint64_t x, uint64_t y, uint64_t w, uint64_t h) {
    fill_rect(x + 6, y + 6, w, h, 0x101018);          // gölge
    fill_rect(x, y, w, h, 0xF4F1EA);                  // gövde
    fill_rect(x, y, w, 28, 0x2B2D42);                 // başlık çubuğu
    fill_rect(x + 10, y + 9, 10, 10, 0xEF476F);       // kapat
    fill_rect(x + 26, y + 9, 10, 10, 0xFFD166);       // küçült
    fill_rect(x + 42, y + 9, 10, 10, 0x06D6A0);       // büyüt
}

// Kernel panic'te ekranın üstüne kırmızı bir şerit çeker (asıl detaylar seri portta).
void panic_screen(void) {
    if (fb == NULL) return;
    fill_rect(0, 0, fb->width, 48, 0xC1121F);
    fill_rect(0, 48, fb->width, 4, 0x780000);
}

static void trigger_test_exception(void) {
#if defined(ANKA_TEST_pf)
    serial_write("AnkaOS: TEST page fault tetikleniyor\n");
    *(volatile uint64_t *)0xdeadbeef000ULL = 42;
#elif defined(ANKA_TEST_gp)
    serial_write("AnkaOS: TEST general protection tetikleniyor\n");
    __asm__ volatile ("movw $0x1234, %%ax; movw %%ax, %%ds" : : : "rax");
#elif defined(ANKA_TEST_de)
    serial_write("AnkaOS: TEST sifira bolme tetikleniyor\n");
    // C'deki 1/x'i GCC bölme komutu olmadan hesaplayabiliyor; doğrudan "div" kullanıyoruz.
    __asm__ volatile ("xorl %%ecx, %%ecx; movl $1, %%eax; xorl %%edx, %%edx; divl %%ecx"
                      : : : "rax", "rcx", "rdx");
#endif
}

// ---- Giriş noktası -----------------------------------------------------------

void kmain(void) {
    serial_init();
    serial_write("AnkaOS: kernel basladi\n");

    gdt_init();
    idt_init();

    // Öz-test: int3 yakalanıp geri dönülebiliyorsa IDT + iretq yolu çalışıyor demektir.
    __asm__ volatile ("int3");
    serial_write("AnkaOS: int3 testinden geri donuldu, IDT calisiyor\n");

    if (!LIMINE_BASE_REVISION_SUPPORTED(limine_base_revision)) {
        serial_write("AnkaOS: Limine base revision desteklenmiyor\n");
        hcf();
    }

    if (framebuffer_request.response == NULL || framebuffer_request.response->framebuffer_count < 1) {
        serial_write("AnkaOS: framebuffer yok\n");
        hcf();
    }

    fb = framebuffer_request.response->framebuffers[0];
    serial_write("AnkaOS: framebuffer ");
    serial_write_dec(fb->width);
    serial_write("x");
    serial_write_dec(fb->height);
    serial_write(" @ ");
    serial_write_dec(fb->bpp);
    serial_write("bpp\n");

    // Masaüstü: dikey gradyan (gece mavisi -> anka turuncusu)
    for (uint64_t y = 0; y < fb->height; y++) {
        uint32_t c = lerp_color(0x1B1F3B, 0xE85D04, y, fb->height);
        fill_rect(0, y, fb->width, 1, c);
    }

    // Ortada bir pencere ve içinde isim
    uint64_t w = fb->width / 2, h = fb->height / 2;
    uint64_t x = (fb->width - w) / 2, y = (fb->height - h) / 2;
    draw_window(x, y, w, h);

    uint64_t scale = w / 48;           // "ANKAOS" ≈ 36 birim genişlik
    if (scale < 1) scale = 1;
    uint64_t text_w = 6 * 6 * scale - scale;
    draw_text("ANKAOS", x + (w - text_w) / 2, y + 28 + (h - 28 - 7 * scale) / 2, scale, 0xE85D04);

    serial_write("AnkaOS: masaustu cizildi\n");

    trigger_test_exception();

    serial_write("AnkaOS: bekleniyor\n");
    hcf();
}
