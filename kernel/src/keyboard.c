// PS/2 klavye sürücüsü (scancode set 1, 8042 denetleyicisinin varsayılan çevirisiyle).
//
// Akış: tuşa basılır -> 8042 IRQ1 üretir -> port 0x60'tan scancode okunur ->
// aktif klavye düzenine (Türkçe Q / US) göre Unicode karaktere çevrilir ->
// halka tampona yazılır -> shell keyboard_getkey() ile okur.
#include "keyboard.h"
#include "irq.h"
#include "io.h"
#include "uwin.h"

#define KBD_DATA   0x60
#define KBD_STATUS 0x64

// Türkçe harfler (Unicode)
#define c_cedil 0x00E7
#define C_CEDIL 0x00C7
#define g_breve 0x011F
#define G_BREVE 0x011E
#define i_dotless 0x0131
#define I_DOT   0x0130
#define o_uml   0x00F6
#define O_UML   0x00D6
#define s_cedil 0x015F
#define S_CEDIL 0x015E
#define u_uml   0x00FC
#define U_UML   0x00DC
#define e_acute 0x00E9

#define NKEYS 0x59

// ---- US düzeni ----
static const uint32_t us_normal[NKEYS] = {
    [0x01] = 27, [0x02] = '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    [0x0F] = '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    [0x1E] = 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    [0x2B] = '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/',
    [0x37] = '*', [0x39] = ' ', [0x56] = '\\',
};
static const uint32_t us_shift[NKEYS] = {
    [0x01] = 27, [0x02] = '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    [0x0F] = '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    [0x1E] = 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    [0x2B] = '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?',
    [0x37] = '*', [0x39] = ' ', [0x56] = '|',
};

// ---- Türkçe Q düzeni ----
static const uint32_t tr_normal[NKEYS] = {
    [0x01] = 27, [0x02] = '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '*', '-', '\b',
    [0x0F] = '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', i_dotless, 'o', 'p', g_breve, u_uml, '\n',
    [0x1E] = 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', s_cedil, 'i', '"',
    [0x2B] = ',', 'z', 'x', 'c', 'v', 'b', 'n', 'm', o_uml, c_cedil, '.',
    [0x37] = '*', [0x39] = ' ', [0x56] = '<',
};
static const uint32_t tr_shift[NKEYS] = {
    [0x01] = 27, [0x02] = '!', '\'', '^', '+', '%', '&', '/', '(', ')', '=', '?', '_', '\b',
    [0x0F] = '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', G_BREVE, U_UML, '\n',
    [0x1E] = 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', S_CEDIL, I_DOT, e_acute,
    [0x2B] = ';', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', O_UML, C_CEDIL, ':',
    [0x37] = '*', [0x39] = ' ', [0x56] = '>',
};
static const uint32_t tr_altgr[NKEYS] = {
    [0x02] = '>', [0x04] = '#', [0x05] = '$', [0x08] = '{', [0x09] = '[', [0x0A] = ']',
    [0x0B] = '}', [0x0C] = '\\', [0x0D] = '|', [0x10] = '@', [0x1B] = '~',
    [0x2B] = '`', [0x56] = '|',
};

static enum kbd_layout layout = KBD_LAYOUT_TR_Q;
static bool shift_l, shift_r, ctrl, alt, altgr, caps, extended;

// Basılan tuşlar için halka tampon (IRQ yazar, shell okur)
#define BUF_SIZE 128
static volatile uint32_t buffer[BUF_SIZE];
static volatile uint32_t head, tail;
static volatile bool ctrl_c_flag;   // Ctrl+C basıldı (tampondan bağımsız; çalışan programı durdurmak için)

static void push_key(uint32_t key) {
    uint32_t next = (head + 1) % BUF_SIZE;
    if (next == tail) return; // dolu: tuşu düşür
    buffer[head] = key;
    head = next;
}

static bool is_letter(uint32_t c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           c == c_cedil || c == g_breve || c == i_dotless || c == o_uml ||
           c == s_cedil || c == u_uml || c == I_DOT || c == 'i';
}

static void handle_extended(uint8_t code, bool released) {
    switch (code) {
    case 0x1D: ctrl = !released; return;   // sağ Ctrl
    case 0x38: altgr = !released; return;  // sağ Alt (AltGr)
    case 0x2A: case 0x36: return;          // PrintScreen'in sahte shift'leri
    }
    if (released) return;
    switch (code) {
    case 0x48: push_key(KEY_UP); break;
    case 0x50: push_key(KEY_DOWN); break;
    case 0x4B: push_key(KEY_LEFT); break;
    case 0x4D: push_key(KEY_RIGHT); break;
    case 0x47: push_key(KEY_HOME); break;
    case 0x4F: push_key(KEY_END); break;
    case 0x53: push_key(KEY_DELETE); break;
    case 0x49: push_key(KEY_PGUP); break;
    case 0x51: push_key(KEY_PGDN); break;
    case 0x1C: push_key('\n'); break;      // keypad Enter
    case 0x35: push_key('/'); break;       // keypad /
    }
}

// Tek bir scancode baytını işler (PS/2 kesmesi ve USB sürücüsü ortak kullanır)
static void handle_scancode(uint8_t sc) {
    if (sc == 0xE0) { extended = true; return; }

    bool released = sc & 0x80;
    uint8_t code = sc & 0x7F;

    if (extended) {
        extended = false;
        handle_extended(code, released);
        return;
    }

    switch (code) {
    case 0x2A: shift_l = !released; return;
    case 0x36: shift_r = !released; return;
    case 0x1D: ctrl = !released; return;
    case 0x38: alt = !released; return;
    case 0x3A: if (!released) caps = !caps; return;
    }
    if (released || code >= NKEYS) return;

    // AltGr (veya Ctrl+Alt) katmanı: Türkçe Q'da @ # $ { [ ] } \ | ~ gibi işaretler
    bool tr = layout == KBD_LAYOUT_TR_Q;
    if (tr && (altgr || (ctrl && alt))) {
        if (tr_altgr[code]) push_key(tr_altgr[code]);
        return;
    }

    if (code == 0x0F) {                    // Tab: Ctrl / Shift ile ayrı kodlar (tarayıcıda sekme / önceki alan)
        push_key(ctrl ? KEY_CTRL_TAB : (shift_l || shift_r) ? KEY_SHIFT_TAB : '\t');
        return;
    }

    // Ctrl+harf -> kontrol karakteri (tuşun US konumundaki harfine göre)
    if (ctrl && us_normal[code] >= 'a' && us_normal[code] <= 'z') {
        // Ctrl+C program durdurma isteği sadece terminal öndeyken: bir program penceresinde
        // (ör. Düzenle) Ctrl+C o programın kendi tuşudur (kopyala)
        if (us_normal[code] == 'c' && !uwin_focused_takes_keys()) ctrl_c_flag = true;
        push_key(us_normal[code] - 'a' + 1);
        return;
    }

    const uint32_t *normal = tr ? tr_normal : us_normal;
    const uint32_t *shifted = tr ? tr_shift : us_shift;
    uint32_t base = normal[code];
    if (!base) return;

    bool shift = shift_l || shift_r;
    bool upper = is_letter(base) ? (shift != caps) : shift;
    push_key(upper ? shifted[code] : base);
}

static void keyboard_irq(struct interrupt_frame *frame) {
    (void)frame;
    handle_scancode(inb(KBD_DATA));
}

// USB klavye sürücüsü tuşları PS/2 scancode'larına çevirip buradan verir (E0 öneki dahil).
// Kesmeler kısa süre kapatılır: PS/2 kesmesi araya girip E0 durumunu bozmasın.
void keyboard_inject_scancode(uint8_t sc) {
    uint64_t f = irq_save();
    handle_scancode(sc);
    irq_restore(f);
}

// Seri konsoldan (Mac terminali / test betiği) gelen hazır karakter
void keyboard_inject_char(uint32_t c) {
    uint64_t f = irq_save();
    if (c == 3 && !uwin_focused_takes_keys()) ctrl_c_flag = true;
    push_key(c);
    irq_restore(f);
}

void keyboard_init(void) {
    while (inb(KBD_STATUS) & 1) inb(KBD_DATA); // bekleyen eski baytları at
    irq_register(IRQ_KEYBOARD, keyboard_irq);
}

bool keyboard_has_key(void) { return head != tail; }

uint32_t keyboard_getkey(void) {
    while (head == tail) cpu_idle();
    uint32_t key = buffer[tail];
    tail = (tail + 1) % BUF_SIZE;
    return key;
}

void keyboard_set_layout(enum kbd_layout l) { layout = l; }
enum kbd_layout keyboard_get_layout(void) { return layout; }

bool keyboard_take_ctrl_c(void) {
    bool v = ctrl_c_flag;
    ctrl_c_flag = false;
    return v;
}

void keyboard_flush(void) { tail = head; }
