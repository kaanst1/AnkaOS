// PS/2 fare sürücüsü (8042 denetleyicisinin ikinci kanalı, IRQ12).
//
// Fare her harekette 3 baytlık paket yollar (tekerlekli "IntelliMouse" kipinde 4: bayt 3 = tekerlek):
//   bayt 0: düğmeler (bit 0-2), her zaman 1 olan bit 3, X/Y işaret bitleri (4, 5), taşma (6, 7)
//   bayt 1: X hareketi, bayt 2: Y hareketi (9 bitlik işaretli sayının alt 8 biti)
// Kesme işleyicisi sadece konumu günceller; çizimi ana akış (ui_poll) yapar.
#include "mouse.h"
#include "irq.h"
#include "io.h"

#define PS2_DATA   0x60
#define PS2_STATUS 0x64
#define PS2_CMD    0x64

#define IRQ_MOUSE 12

static volatile int64_t mx, my;
static volatile uint8_t mbuttons;
static volatile bool changed;
static volatile int mwheel;
static int packet_len = 3;
static int64_t max_x, max_y;

static uint8_t packet[4];
static volatile uint64_t bytes_seen, bytes_dropped, packets_ok;
static int packet_idx;

// Denetleyiciye yazmadan önce giriş tamponunun boşalmasını bekle
static bool wait_write(void) {
    for (int i = 0; i < 100000; i++)
        if ((inb(PS2_STATUS) & 0x02) == 0) return true;
    return false;
}

// Okunacak veri gelmesini bekle
static bool wait_read(void) {
    for (int i = 0; i < 100000; i++)
        if (inb(PS2_STATUS) & 0x01) return true;
    return false;
}

static void ctrl_cmd(uint8_t cmd) { wait_write(); outb(PS2_CMD, cmd); }

// Fareye komut gönder (0xD4 öneki "sonraki bayt ikinci kanala") ve ACK (0xFA) bekle
static bool mouse_cmd(uint8_t cmd) {
    ctrl_cmd(0xD4);
    wait_write();
    outb(PS2_DATA, cmd);
    return wait_read() && inb(PS2_DATA) == 0xFA;
}

static void mouse_irq(struct interrupt_frame *frame) {
    (void)frame;
    uint8_t b = inb(PS2_DATA);
    bytes_seen++;

    // Geç gelen komut onayı (ACK, 0xFA): 3. biti 1 olduğu için paket başı sanılıp
    // ilk gerçek paketi bozuyordu. Paket başında ACK'ı yok say (taşma bitleri dolu
    // olduğundan gerçek bir paket başı olsa da zaten atılırdı).
    if (packet_idx == 0 && b == 0xFA) { bytes_dropped++; return; }
    // Senkron: ilk baytın 3. biti her zaman 1; değilse paketin ortasındayız, at.
    if (packet_idx == 0 && !(b & 0x08)) { bytes_dropped++; return; }
    packet[packet_idx++] = b;
    if (packet_idx < packet_len) return;
    packet_idx = 0;

    uint8_t flags = packet[0];
    if (flags & 0xC0) { bytes_dropped += 3; return; } // taşma: güvenilmez paket
    packets_ok++;

    int64_t dx = (int64_t)packet[1] - ((flags & 0x10) ? 256 : 0);
    int64_t dy = (int64_t)packet[2] - ((flags & 0x20) ? 256 : 0);

    int64_t nx = mx + dx, ny = my - dy; // farede yukarı = pozitif, ekranda aşağı = pozitif
    if (nx < 0) nx = 0;
    if (ny < 0) ny = 0;
    if (nx > max_x) nx = max_x;
    if (ny > max_y) ny = max_y;
    mx = nx;
    my = ny;
    mbuttons = flags & 0x07;
    if (packet_len == 4) mwheel += (int8_t)(packet[3] << 4) >> 4;   // alt 4 bit, işaretli
    changed = true;
}

bool mouse_init(uint32_t screen_w, uint32_t screen_h) {
    max_x = screen_w - 1;
    max_y = screen_h - 1;
    mx = screen_w / 2;
    my = screen_h / 2;

    ctrl_cmd(0xA8);                       // ikinci kanalı (fare) aç
    ctrl_cmd(0x20);                       // yapılandırma baytını oku
    if (!wait_read()) return false;
    uint8_t cfg = inb(PS2_DATA);
    cfg |= 0x02;                          // IRQ12'yi aç
    cfg &= (uint8_t)~0x20;                // fare saatini aç
    ctrl_cmd(0x60);                       // yapılandırma baytını yaz
    wait_write();
    outb(PS2_DATA, cfg);

    if (!mouse_cmd(0xF6)) return false;   // varsayılan ayarlar
    // Tekerlek: örnekleme hızı 200, 100, 80 dizisi IntelliMouse kipini açar; kimlik 3 olur
    if (mouse_cmd(0xF3) && mouse_cmd(200) && mouse_cmd(0xF3) && mouse_cmd(100) && mouse_cmd(0xF3) && mouse_cmd(80)
        && mouse_cmd(0xF2) && wait_read()) {
        uint8_t id = inb(PS2_DATA);
        if (id == 3 || id == 4) packet_len = 4;
    }
    if (!mouse_cmd(0xF4)) return false;   // veri akışını başlat

    while (inb(PS2_STATUS) & 0x01) inb(PS2_DATA); // artık baytları at
    irq_register(IRQ_MOUSE, mouse_irq);
    changed = true;
    return true;
}

bool mouse_poll(struct mouse_state *out) {
    if (!changed) return false;
    uint64_t flags;                       // üç alanı tutarlı oku: kesmeleri kısa süre kapat
    __asm__ volatile ("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    changed = false;
    out->x = mx;
    out->y = my;
    out->buttons = mbuttons;
    out->wheel = mwheel;
    mwheel = 0;
    if (flags & 0x200) irq_enable();      // önceden açıksa geri aç
    return true;
}

bool mouse_has_wheel(void) { return packet_len == 4; }

void mouse_debug(uint64_t *seen, uint64_t *dropped, uint64_t *packets) {
    *seen = bytes_seen;
    *dropped = bytes_dropped;
    *packets = packets_ok;
}

// USB fare: göreli hareket (dy ekranda aşağı pozitif) ve düğmeler
void mouse_inject(int dx, int dy, int wheel, uint8_t buttons) {
    uint64_t f = irq_save();
    int64_t nx = mx + dx, ny = my + dy;
    if (nx < 0) nx = 0;
    if (ny < 0) ny = 0;
    if (nx > max_x) nx = max_x;
    if (ny > max_y) ny = max_y;
    mx = nx;
    my = ny;
    mbuttons = buttons & 0x07;
    mwheel += wheel;
    changed = true;
    irq_restore(f);
}
