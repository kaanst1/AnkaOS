// COM1 seri port: ekran çökse bile log alabildiğimiz en güvenilir kanal.
#include "serial.h"
#include "io.h"
#include "irq.h"
#include "keyboard.h"
#include "timer.h"
#include "sched.h"

#define COM1 0x3F8
#define COM2 0x2F8

static void port_init(uint16_t port, uint16_t divisor) {
    outb(port + 1, 0x00);                   // kesmeleri kapat
    outb(port + 3, 0x80);                   // DLAB aç (baud bölen ayarı)
    outb(port + 0, divisor & 0xFF);         // 115200 / divisor baud
    outb(port + 1, divisor >> 8);
    outb(port + 3, 0x03);                   // 8 bit, parite yok, 1 stop bit
    outb(port + 2, 0xC7);                   // FIFO aç
    outb(port + 4, 0x0B);
}

static void port_putc(uint16_t port, char c) {
    while ((inb(port + 5) & 0x20) == 0) { }
    outb(port, (uint8_t)c);
}

void serial_init(void) { port_init(COM1, 3); } // 38400 baud

static void serial_putc(char c) { port_putc(COM1, c); }

// ---- COM2: AI köprüsü kanalı (Mac'teki tools/anka_bridge.py) ----
void serial2_init(void) { port_init(COM2, 1); } // 115200 baud

// Port gerçekten var mı? Yoksa okumalar 0xFF döner.
bool serial2_present(void) { return inb(COM2 + 5) != 0xFF; }

void serial2_write(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) port_putc(COM2, s[i]);
}

int serial2_read(void) {
    if ((inb(COM2 + 5) & 0x01) == 0) return -1; // veri yok
    return inb(COM2);
}

void serial_write(const char *s) {
    for (; *s; s++) {
        if (*s == '\n') serial_putc('\r');
        serial_putc(*s);
    }
}

void serial_write_dec(uint64_t n) {
    char buf[21];
    int i = 20;
    buf[i] = '\0';
    if (n == 0) buf[--i] = '0';
    while (n > 0) {
        buf[--i] = (char)('0' + n % 10);
        n /= 10;
    }
    serial_write(&buf[i]);
}

void serial_write_hex(uint64_t n) {
    static const char digits[] = "0123456789abcdef";
    char buf[19];
    buf[0] = '0';
    buf[1] = 'x';
    for (int i = 0; i < 16; i++)
        buf[2 + i] = digits[(n >> (60 - 4 * i)) & 0xF];
    buf[18] = '\0';
    serial_write(buf);
}

// ---- COM1 girişi: seri konsoldan yazılanlar klavyeden gelmiş gibi işlenir ----
// Mac terminali (make run, -serial stdio) ve otomatik testler (tools/anka_test.py) bunu kullanır.
// UTF-8 çözülür; \r -> \n, DEL -> Backspace, ESC [ A/B/C/D/H/F, ESC [ 3~ / 5~ / 6~ -> özel tuşlar.
static uint32_t u8_cp;          // birikmekte olan UTF-8 kod noktası
static int u8_left;             // beklenen devam baytı
static uint64_t esc_at;          // ESC'nin geldiği tick (tek başına Esc tuşu mu, dizinin başı mı)
static int esc_state;           // 0: normal, 1: ESC görüldü, 2: ESC [ görüldü
static int esc_num;

static void serial_key(uint32_t c) { keyboard_inject_char(c); }

static void serial_byte(uint8_t b) {
    if (b == 0x1C) { sched_debug_dump(); return; }     // Ctrl+\ tuşu: görev dökümü (takılma ayıklaması)
    if (esc_state == 1) {
        if (b == '[' || b == 'O') { esc_state = 2; esc_num = 0; return; }
        esc_state = 0;
        serial_key(27);
    } else if (esc_state == 2) {
        if (b >= '0' && b <= '9') { esc_num = esc_num * 10 + (b - '0'); return; }
        esc_state = 0;
        switch (b) {
        case 'A': serial_key(KEY_UP); break;
        case 'B': serial_key(KEY_DOWN); break;
        case 'C': serial_key(KEY_RIGHT); break;
        case 'D': serial_key(KEY_LEFT); break;
        case 'H': serial_key(KEY_HOME); break;
        case 'F': serial_key(KEY_END); break;
        case '~':
            if (esc_num == 3) serial_key(KEY_DELETE);
            else if (esc_num == 5) serial_key(KEY_PGUP);
            else if (esc_num == 6) serial_key(KEY_PGDN);
            else if (esc_num == 1) serial_key(KEY_HOME);
            else if (esc_num == 4) serial_key(KEY_END);
            break;
        }
        return;
    }
    if (u8_left) {
        if ((b & 0xC0) == 0x80) {
            u8_cp = (u8_cp << 6) | (b & 0x3F);
            if (--u8_left == 0) serial_key(u8_cp);
            return;
        }
        u8_left = 0;            // bozuk dizi: baştan
    }
    if (b >= 0xF0)      { u8_cp = b & 0x07; u8_left = 3; }
    else if (b >= 0xE0) { u8_cp = b & 0x0F; u8_left = 2; }
    else if (b >= 0xC0) { u8_cp = b & 0x1F; u8_left = 1; }
    else if (b >= 0x80) { }                       // tek başına devam baytı: at
    else if (b == 27)   { esc_state = 1; }
    else if (b == '\r') serial_key('\n');
    else if (b == 0x7F) serial_key('\b');
    else serial_key(b);
}

static void serial_irq(struct interrupt_frame *frame) {
    (void)frame;
    while (inb(COM1 + 5) & 0x01) serial_byte(inb(COM1));
    if (esc_state == 1) esc_at = timer_ticks();   // devamı (ör. "[D") yolda olabilir: serial_tick karar verir
}

// Zamanlayıcıdan her tick: ESC'den sonra 30 ms içinde '[' gelmediyse tek başına Esc tuşuydu
void serial_tick(void) {
    if (esc_state == 1 && esc_at && timer_ticks() - esc_at >= 30) { esc_state = 0; esc_at = 0; serial_key(27); }
}

void serial_input_init(void) {
    while (inb(COM1 + 5) & 0x01) inb(COM1);      // açılıştan kalan baytları at
    irq_register(4, serial_irq);
    outb(COM1 + 1, 0x01);                       // "veri geldi" kesmesi
}
