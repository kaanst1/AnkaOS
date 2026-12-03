// Mark AI istemcisi. Protokol ayrıntıları: tools/anka_bridge.py
#include <stddef.h>
#include <stdint.h>
#include "ai.h"
#include "serial.h"
#include "console.h"
#include "kprintf.h"
#include "keyboard.h"
#include "timer.h"
#include "irq.h"
#include "gfx.h"
#include "ui.h"

#define ACK 0x06
#define EOT 0x04
#define NAK 0x15

#define COLOR_MARK 0x4CC9F0
#define COLOR_TEXT 0xE0DED4
#define COLOR_DIM  0x8D8B85
#define COLOR_ERR  0xEF476F

#define ACK_TIMEOUT_MS    1500
#define ANSWER_TIMEOUT_MS 180000   // bu kadar süre hiç bayt gelmezse vazgeç

static bool port_ok;

void ai_init(void) {
    serial2_init();
    port_ok = serial2_present();
}

static void drain(void) {
    while (serial2_read() >= 0) { }
}

// Belirli bir baytı bekler; zaman aşımında false.
static bool wait_byte(int want, uint64_t timeout_ms) {
    uint64_t deadline = timer_ticks() + timeout_ms * TIMER_HZ / 1000;
    while (timer_ticks() < deadline) {
        int c = serial2_read();
        if (c == want) return true;
        if (c < 0) cpu_idle();
    }
    return false;
}

bool ai_available(void) {
    if (!port_ok) return false;
    drain();
    serial2_write("P\n", 2);
    return wait_byte(ACK, 300) && wait_byte(EOT, 300);
}

static void bridge_missing(void) {
    console_set_color(COLOR_ERR);
    kprintf("Mark'a bağlanılamadı: AI köprüsü yanıt vermiyor.\n");
    console_set_color(COLOR_DIM);
    kprintf("Mac'te AnkaOS'u 'make run-ai' ile başlat (köprüyü de açar).\n");
    console_set_color(COLOR_TEXT);
}

void ai_reset(void) {
    if (!ai_available()) { bridge_missing(); return; }
    serial2_write("R\n", 2);
    if (wait_byte(ACK, ACK_TIMEOUT_MS) && wait_byte(EOT, ACK_TIMEOUT_MS)) {
        console_set_color(COLOR_DIM);
        kprintf("Mark ile yeni sohbet başladı.\n");
        console_set_color(COLOR_TEXT);
    }
}

void ai_ask(const char *question) {
    if (!port_ok) { bridge_missing(); return; }
    drain();

    size_t len = 0;
    while (question[len]) len++;
    serial2_write("Q", 1);
    serial2_write(question, len);
    serial2_write("\n", 1);

    if (!wait_byte(ACK, ACK_TIMEOUT_MS)) { bridge_missing(); return; }

    console_set_word_wrap(true);
    const char *thinking = "Mark düşünüyor...";
    console_set_color(COLOR_DIM);
    console_write(thinking);
    bool thinking_shown = true;

    char utf8[5];
    int utf8_len = 0, utf8_need = 0;
    bool cancelled = false, error = false;
    uint64_t last_byte = timer_ticks();

    for (;;) {
        // Ctrl+C: köprüye iptal gönder, gelen kalan baytları EOT'ye kadar yut
        while (keyboard_has_key()) {
            if (keyboard_getkey() == 3 && !cancelled) {
                cancelled = true;
                serial2_write("C\n", 2);
            }
        }

        int c = serial2_read();
        if (c < 0) {
            if (timer_ticks() - last_byte > (uint64_t)ANSWER_TIMEOUT_MS * TIMER_HZ / 1000) {
                cancelled = true;
                break;
            }
            ui_poll();
            cpu_idle();
            continue;
        }
        last_byte = timer_ticks();

        if (thinking_shown && !cancelled) {
            // "düşünüyor..." yazısını sil, yerine "Mark: " koy
            for (const char *p = thinking; *p; ) { utf8_next(&p); console_putc('\b'); }
            console_set_color(COLOR_MARK);
            kprintf("Mark: ");
            console_set_color(COLOR_TEXT);
            thinking_shown = false;
        }

        if (c == EOT) break;
        if (c == NAK) {
            error = true;
            console_set_color(COLOR_ERR);
            kprintf("[hata] ");
            continue;
        }
        if (cancelled) continue;

        // UTF-8 baytlarını tam karakter olunca bas
        uint8_t b = (uint8_t)c;
        if (utf8_need == 0) {
            utf8_len = 0;
            utf8_need = b < 0x80 ? 1 : (b & 0xE0) == 0xC0 ? 2 : (b & 0xF0) == 0xE0 ? 3 : 4;
        }
        utf8[utf8_len++] = (char)b;
        if (utf8_len == utf8_need) {
            utf8[utf8_len] = '\0';
            kprintf("%s", utf8);
            utf8_need = 0;
        }
    }

    if (cancelled) {
        console_set_color(COLOR_DIM);
        kprintf(thinking_shown ? " iptal edildi." : " [iptal]");
    }
    (void)error;
    console_set_color(COLOR_TEXT);
    kprintf("\n");
    console_set_word_wrap(false);
}
