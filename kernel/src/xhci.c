// USB 3 denetleyicisi (xHCI) sürücüsü + HID önyükleme (boot) protokolü klavye ve fare.
//
// xHCI ile konuşma halkalar (ring) üzerinden olur; her halka 16 baytlık TRB'lerden oluşur:
//   komut halkası    : biz yazarız (Enable Slot, Address Device, Configure Endpoint...)
//   olay halkası     : denetleyici yazar (komut bitti, aktarım bitti, port değişti)
//   aktarım halkaları: her uç nokta (endpoint) için bir tane; biz TRB koyar, "kapı zili"ni çalarız
// Sahiplik "cycle" bitiyle belirlenir: halka her başa sardığında beklenen bit tersine döner.
//
// Kesme kullanılmıyor: "usb" görevi olay halkasını birkaç ms'de bir yoklar. Klavye raporları
// PS/2 scancode'larına çevrilip klavye sürücüsüne verilir; böylece Türkçe Q düzeni, Ctrl+C
// vb. aynen çalışır. USB klavyeler tuş tekrarı yapmaz, tekrar burada yazılımla üretilir.
//
// Sınırlar: hub zinciri en fazla 4 kat, USB 3 hub'larının sadece USB 2 tarafı, sadece
// boot protokolü (her USB klavye/fare bunu destekler), denetleyici başına 32 yuva.
#include <stddef.h>
#include "usb.h"
#include "pci.h"
#include "mm.h"
#include "sched.h"
#include "timer.h"
#include "keyboard.h"
#include "mouse.h"
#include "ui.h"
#include "kprintf.h"

#define memset __builtin_memset
#define memcpy __builtin_memcpy

#define TRB_NORMAL      1
#define TRB_SETUP       2
#define TRB_DATA        3
#define TRB_STATUS      4
#define TRB_LINK        6
#define TRB_ENABLE_SLOT 9
#define TRB_DISABLE_SLOT 10
#define TRB_ADDRESS     11
#define TRB_CONFIG_EP   12
#define TRB_EVALUATE    13
#define TRB_EV_TRANSFER 32
#define TRB_EV_COMMAND  33
#define TRB_EV_PORT     34

#define CC_SUCCESS 1
#define CC_SHORT   13

#define RING_TRBS 256               // bir sayfa = 256 TRB (sonuncusu Link)
#define MAX_HC    4
#define MAX_SLOTS 32
#define MAX_DEVS  16

struct trb { uint64_t param; uint32_t status, control; };

struct ring {
    volatile struct trb *trbs;
    uint64_t phys;
    uint32_t idx, cycle;
};

struct xhci;

struct hid_ep {
    int kind;                       // 1 klavye, 2 fare
    int dci, mps, iface;
    struct ring ring;
    uint8_t *buf;
    uint64_t buf_phys;
    uint8_t prev[8];                // klavye: önceki rapor
    uint8_t rep_usage;              // klavye: basılı tutulan son tuş (tekrar için)
    uint64_t rep_next;
};

struct usb_dev {
    bool used;
    struct xhci *hc;
    int slot, port, speed;
    struct ring ep0;
    uint8_t *in;                    // giriş bağlamı (Input Context)
    uint64_t in_phys, out_phys;
    uint8_t *buf;                   // kontrol aktarımları için bir sayfa
    uint64_t buf_phys;
    uint16_t vendor, product;
    uint8_t dev_class;
    bool hub;
    struct usb_dev *parent;         // hub arkasındaysa hub'ı (NULL: kök port)
    int parent_port, depth;
    uint32_t route;                 // xHCI rota dizesi (her hub katmanı için 4 bit port)
    uint8_t tt_slot, tt_port;       // yavaş aygıt hızlı hub arkasında: çeviren hub
    uint8_t hub_ports, config_value;
    bool hub_ready;
    uint64_t hub_next_poll;
    uint32_t failed_ports;
    int nhid;
    struct hid_ep hid[2];
};

struct xhci {
    int index;
    const struct pci_device *pci;
    volatile uint8_t *base;
    volatile uint32_t *op, *rt, *db;
    int max_slots, max_ports, csz;
    uint64_t *dcbaa;
    struct ring cmd;
    volatile struct trb *ev;        // olay halkası
    uint64_t ev_phys;
    uint32_t ev_idx, ev_cycle;
    // senkron beklemeler
    volatile bool cmd_done;
    struct trb cmd_ev;
    volatile int xfer_slot;         // 0 = beklenen yok
    volatile bool xfer_done;
    struct trb xfer_ev;
    volatile uint32_t port_pending; // durum değişikliği gelen portlar (bit = port-1)
    struct usb_dev *slot_dev[MAX_SLOTS + 1];
};

static struct xhci hcs[MAX_HC];
static int hc_count;
static struct usb_dev devs[MAX_DEVS];
static uint64_t kbd_reports, mouse_reports;

// ---- register erişimi ----------------------------------------------------------

static inline uint32_t op_read(struct xhci *h, uint32_t off) { return h->op[off / 4]; }
static inline void op_write(struct xhci *h, uint32_t off, uint32_t v) { h->op[off / 4] = v; }
static inline void op_write64(struct xhci *h, uint32_t off, uint64_t v) {
    h->op[off / 4] = (uint32_t)v;
    h->op[off / 4 + 1] = (uint32_t)(v >> 32);
}
#define USBCMD 0x00
#define USBSTS 0x04
#define CRCR   0x18
#define DCBAAP 0x30
#define CONFIG 0x38
static inline uint32_t portsc_off(int port) { return 0x400 + 0x10 * (uint32_t)(port - 1); }

// İnterrupter 0 register'ları (runtime alanı + 0x20)
static inline void ir_write(struct xhci *h, uint32_t off, uint32_t v) { h->rt[(0x20 + off) / 4] = v; }
static inline void ir_write64(struct xhci *h, uint32_t off, uint64_t v) {
    h->rt[(0x20 + off) / 4] = (uint32_t)v;
    h->rt[(0x20 + off) / 4 + 1] = (uint32_t)(v >> 32);
}

static uint64_t alloc_page(void **virt) {
    uint64_t p = pmm_alloc();
    *virt = NULL;
    if (!p) return 0;
    *virt = phys_to_virt(p);
    memset(*virt, 0, PAGE_SIZE);
    return p;
}

static bool ring_init(struct ring *r) {
    void *v;
    r->phys = alloc_page(&v);
    if (!r->phys) return false;
    r->trbs = v;
    r->idx = 0;
    r->cycle = 1;
    return true;
}

// TRB ekler, fiziksel adresini döner. Son yuvaya gelince Link TRB ile başa sarar.
static uint64_t ring_push(struct ring *r, uint64_t param, uint32_t status, uint32_t control) {
    volatile struct trb *t = &r->trbs[r->idx];
    uint64_t at = r->phys + r->idx * sizeof(struct trb);
    t->param = param;
    t->status = status;
    __asm__ volatile ("" ::: "memory");
    t->control = (control & ~1u) | r->cycle;     // sahipliği en son devret
    if (++r->idx == RING_TRBS - 1) {
        volatile struct trb *l = &r->trbs[r->idx];
        l->param = r->phys;
        l->status = 0;
        __asm__ volatile ("" ::: "memory");
        l->control = (TRB_LINK << 10) | (1u << 1) | r->cycle;   // bit 1: cycle'ı çevir
        r->idx = 0;
        r->cycle ^= 1;
    }
    return at;
}

static inline void doorbell(struct xhci *h, int slot, uint32_t target) {
    __asm__ volatile ("mfence" ::: "memory");
    h->db[slot] = target;
}

static void sleep_ms(uint64_t ms) {
    if (sched_active()) task_sleep_ms(ms);
    else { uint64_t end = timer_ticks() + ms; while (timer_ticks() < end) __asm__ volatile ("pause"); }
}

// ---- HID raporları -------------------------------------------------------------

// HID kullanım kodu (0x04-0x64) -> PS/2 set 1 scancode; 0x100 biti = E0 önekli
static const uint16_t hid_to_ps2[0x65] = {
    [0x04] = 0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
             0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C,
    [0x1E] = 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,
    [0x28] = 0x1C, 0x01, 0x0E, 0x0F, 0x39, 0x0C, 0x0D, 0x1A, 0x1B, 0x2B, 0x2B, 0x27, 0x28,
             0x29, 0x33, 0x34, 0x35, 0x3A,
    [0x3A] = 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x57, 0x58,
    [0x47] = 0x46,
    [0x49] = 0x152, 0x147, 0x149, 0x153, 0x14F, 0x151, 0x14D, 0x14B, 0x150, 0x148,
    [0x53] = 0x45, 0x135, 0x37, 0x4A, 0x4E, 0x11C,
             0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49, 0x52, 0x53,
    [0x64] = 0x56,
};
// Değiştirici tuş bitleri: LCtrl LShift LAlt LGUI RCtrl RShift RAlt RGUI
static const uint16_t mod_to_ps2[8] = { 0x1D, 0x2A, 0x38, 0, 0x11D, 0x36, 0x138, 0 };

static void send_ps2(uint16_t code, bool released) {
    if (!code) return;
    if (code & 0x100) keyboard_inject_scancode(0xE0);
    keyboard_inject_scancode((uint8_t)((code & 0x7F) | (released ? 0x80 : 0)));
}

static bool report_has(const uint8_t *r, uint8_t usage) {
    for (int i = 2; i < 8; i++) if (r[i] == usage) return true;
    return false;
}

#define REPEAT_DELAY 500
#define REPEAT_RATE  33

static void keyboard_report(struct hid_ep *e, const uint8_t *r, uint32_t len) {
    if (len < 8) return;
    if (r[2] == 0x01) return;                     // "çok fazla tuş" (rollover) hatası
    kbd_reports++;
    uint8_t changed = r[0] ^ e->prev[0];
    for (int b = 0; b < 8; b++)
        if (changed & (1 << b)) send_ps2(mod_to_ps2[b], !(r[0] & (1 << b)));
    for (int i = 2; i < 8; i++) {                 // bırakılanlar
        uint8_t u = e->prev[i];
        if (u >= 4 && u < 0x65 && !report_has(r, u)) {
            send_ps2(hid_to_ps2[u], true);
            if (e->rep_usage == u) e->rep_usage = 0;
        }
    }
    for (int i = 2; i < 8; i++) {                 // yeni basılanlar
        uint8_t u = r[i];
        if (u >= 4 && u < 0x65 && !report_has(e->prev, u)) {
            send_ps2(hid_to_ps2[u], false);
            e->rep_usage = u;
            e->rep_next = timer_ticks() + REPEAT_DELAY;
        }
    }
    memcpy(e->prev, r, 8);
}

static void keyboard_repeat(struct hid_ep *e) {
    if (!e->rep_usage || timer_ticks() < e->rep_next) return;
    send_ps2(hid_to_ps2[e->rep_usage], false);    // PS/2'deki gibi tekrar = yeni "basıldı"
    e->rep_next = timer_ticks() + REPEAT_RATE;
}

static void mouse_report(const uint8_t *r, uint32_t len) {
    if (len < 3) return;
    mouse_reports++;
    // 4. bayt (varsa) tekerlek: HID'de pozitif = yukarı, bizde pozitif = aşağı
    mouse_inject((int8_t)r[1], (int8_t)r[2], len >= 4 ? -(int8_t)r[3] : 0, r[0]);
}

static void hid_queue(struct usb_dev *d, struct hid_ep *e) {
    ring_push(&e->ring, e->buf_phys, (uint32_t)e->mps, (TRB_NORMAL << 10) | (1u << 5) | (1u << 2));
    doorbell(d->hc, d->slot, (uint32_t)e->dci);
}

// ---- olay halkası --------------------------------------------------------------

static void handle_transfer(struct xhci *h, const struct trb *ev) {
    int slot = (int)(ev->control >> 24), dci = (int)((ev->control >> 16) & 0x1F);
    if (dci == 1) {                                // kontrol aktarımı: bekleyene teslim
        if (slot == h->xfer_slot) { h->xfer_ev = *ev; h->xfer_done = true; }
        return;
    }
    struct usb_dev *d = slot <= MAX_SLOTS ? h->slot_dev[slot] : NULL;
    if (!d) return;
    for (int i = 0; i < d->nhid; i++) {
        struct hid_ep *e = &d->hid[i];
        if (e->dci != dci) continue;
        uint32_t cc = ev->status >> 24;
        if (cc == CC_SUCCESS || cc == CC_SHORT) {
            uint32_t got = (uint32_t)e->mps - (ev->status & 0xFFFFFF);
            if (e->kind == 1) keyboard_report(e, e->buf, got);
            else mouse_report(e->buf, got);
            hid_queue(d, e);                       // sıradaki raporu iste
        }
        // hata (ör. aygıt söküldü): uç nokta durdu, yeniden kuyruğa koymuyoruz
        return;
    }
}

static void poll_events(struct xhci *h) {
    bool any = false;
    for (;;) {
        volatile struct trb *t = &h->ev[h->ev_idx];
        uint32_t ctl = t->control;
        if ((ctl & 1) != h->ev_cycle) break;
        __asm__ volatile ("" ::: "memory");
        struct trb ev = { t->param, t->status, ctl };
        if (++h->ev_idx == RING_TRBS) { h->ev_idx = 0; h->ev_cycle ^= 1; }
        any = true;
        switch ((ev.control >> 10) & 0x3F) {
        case TRB_EV_COMMAND: h->cmd_ev = ev; h->cmd_done = true; break;
        case TRB_EV_TRANSFER: handle_transfer(h, &ev); break;
        case TRB_EV_PORT: {
            int port = (int)((ev.param >> 24) & 0xFF);
            if (port >= 1 && port <= 32) h->port_pending |= 1u << (port - 1);
            break;
        }
        }
    }
    if (any) ir_write64(h, 0x18, (h->ev_phys + h->ev_idx * sizeof(struct trb)) | (1u << 3));
}

// Komut gönderir; tamamlanma kodunu döner (0 = zaman aşımı)
static uint32_t command(struct xhci *h, uint64_t param, uint32_t control, uint32_t *slot_out) {
    h->cmd_done = false;
    ring_push(&h->cmd, param, 0, control);
    doorbell(h, 0, 0);
    for (int i = 0; i < 1000 && !h->cmd_done; i++) {
        poll_events(h);
        if (!h->cmd_done) sleep_ms(1);
    }
    if (!h->cmd_done) return 0;
    if (slot_out) *slot_out = h->cmd_ev.control >> 24;
    return h->cmd_ev.status >> 24;
}

// Kontrol aktarımı (ep0). Veri d->buf'a gelir/oradan gider. Tamamlanma kodunu döner.
static uint32_t control(struct usb_dev *d, uint8_t rtype, uint8_t req, uint16_t value,
                        uint16_t index, uint16_t len) {
    struct xhci *h = d->hc;
    uint64_t setup = rtype | ((uint64_t)req << 8) | ((uint64_t)value << 16) |
                     ((uint64_t)index << 32) | ((uint64_t)len << 48);
    bool in = rtype & 0x80;
    uint32_t trt = len ? (in ? 3 : 2) : 0;
    h->xfer_done = false;
    h->xfer_slot = d->slot;
    ring_push(&d->ep0, setup, 8, (TRB_SETUP << 10) | (1u << 6) | (trt << 16));
    if (len) ring_push(&d->ep0, d->buf_phys, len, (TRB_DATA << 10) | (in ? 1u << 16 : 0));
    ring_push(&d->ep0, 0, 0, (TRB_STATUS << 10) | ((len && in) ? 0 : 1u << 16) | (1u << 5));
    doorbell(h, d->slot, 1);
    for (int i = 0; i < 1000 && !h->xfer_done; i++) {
        poll_events(h);
        if (!h->xfer_done) sleep_ms(1);
    }
    h->xfer_slot = 0;
    if (!h->xfer_done) return 0;
    return h->xfer_ev.status >> 24;
}

// ---- aygıt sayımı (enumeration) ------------------------------------------------

static inline uint32_t *in_ctx(struct usb_dev *d, int i) { return (uint32_t *)(d->in + i * d->hc->csz); }

static const char *speed_name(int s) {
    switch (s) { case 1: return "12 Mbit (full)"; case 2: return "1.5 Mbit (low)";
                 case 3: return "480 Mbit (high)"; case 4: return "5 Gbit (super)";
                 case 5: return "10 Gbit (super+)"; }
    return "?";
}

// Kesme uç noktası aralığı (xHCI: 2^n * 125 µs)
static uint32_t ep_interval(int speed, uint8_t b) {
    if (speed == 3 || speed >= 4) { int v = b ? b - 1 : 0; return (uint32_t)(v > 15 ? 15 : v); }
    uint32_t frames = (uint32_t)(b ? b : 1) * 8, n = 3;   // full/low: bInterval ms cinsinden
    while (n < 10 && (1u << (n + 1)) <= frames) n++;       // 2^n * 125 µs <= bInterval
    return n;
}

static bool port_reset(struct xhci *h, int port) {
    uint32_t off = portsc_off(port);
    uint32_t sc = op_read(h, off);
    // Yazarken: PED (bit 1, yazınca kapanır) ve değişim bitleri (16-23, yaz-1-temizle) 0 kalmalı
    op_write(h, off, (sc & ~((1u << 1) | 0x00FF0000u)) | (1u << 4));
    for (int i = 0; i < 500; i++) {
        sleep_ms(1);
        sc = op_read(h, off);
        if (sc & (1u << 21)) break;                // PRC: reset bitti
    }
    op_write(h, off, (sc & ~((1u << 1) | 0x00FF0000u)) | (sc & 0x00FE0000u));
    sleep_ms(10);                                  // USB: reset sonrası toparlanma süresi
    return op_read(h, off) & (1u << 1);
}

static void hid_setup(struct usb_dev *d);
static void hub_setup(struct usb_dev *d);

// Yuva bağlamının adresleme alanları (rota, hız, kök port, hub/TT bilgisi)
static void fill_slot(struct usb_dev *d, uint32_t *s, uint32_t ctx_entries) {
    s[0] = d->route | ((uint32_t)d->speed << 20) | (ctx_entries << 27) |
           (d->hub && d->hub_ports ? 1u << 26 : 0);
    s[1] = ((uint32_t)d->port << 16) | ((uint32_t)d->hub_ports << 24);
    s[2] = (uint32_t)d->tt_slot | ((uint32_t)d->tt_port << 8);
}

// Etkin bir porta bağlı aygıta adres verir ve sürücüsünü bağlar.
// parent == NULL: kök port. Aksi halde hub'ın parent_port numaralı portu.
static void setup_device(struct xhci *h, int root_port, int speed, struct usb_dev *parent, int parent_port) {
    struct usb_dev *d = NULL;
    for (int i = 0; i < MAX_DEVS; i++) if (!devs[i].used) { d = &devs[i]; break; }
    if (!d) return;

    uint32_t slot = 0;
    if (command(h, 0, TRB_ENABLE_SLOT << 10, &slot) != CC_SUCCESS || !slot || slot > MAX_SLOTS) {
        kprintf("usb: port %d için yuva açılamadı\n", root_port);
        return;
    }
    memset(d, 0, sizeof *d);
    d->hc = h;
    d->slot = (int)slot;
    d->port = root_port;
    d->speed = speed;
    d->parent = parent;
    d->parent_port = parent_port;
    if (parent) {
        d->depth = parent->depth + 1;
        d->route = parent->route | ((uint32_t)(parent_port > 15 ? 15 : parent_port) << (4 * parent->depth));
        if (speed <= 2 && parent->speed == 3) {       // yavaş aygıt hızlı hub'da: hub'ın TT'si çevirir
            d->tt_slot = (uint8_t)parent->slot;
            d->tt_port = (uint8_t)parent_port;
        } else {
            d->tt_slot = parent->tt_slot;
            d->tt_port = parent->tt_port;
        }
    }
    void *v;
    d->in_phys = alloc_page(&v); d->in = v;
    d->out_phys = alloc_page(&v);
    d->buf_phys = alloc_page(&v); d->buf = v;
    if (!d->in_phys || !d->out_phys || !d->buf_phys || !ring_init(&d->ep0)) return;
    h->dcbaa[slot] = d->out_phys;

    int mps0 = speed >= 4 ? 512 : speed == 3 ? 64 : 8;
    in_ctx(d, 0)[1] = 0x3;                         // ekle: yuva + ep0
    fill_slot(d, in_ctx(d, 1), 1);
    uint32_t *e0 = in_ctx(d, 2);
    e0[1] = (3u << 1) | (4u << 3) | ((uint32_t)mps0 << 16);   // CErr 3, tip: kontrol
    e0[2] = (uint32_t)d->ep0.phys | 1;
    e0[3] = (uint32_t)(d->ep0.phys >> 32);
    e0[4] = 8;
    if (command(h, d->in_phys, (TRB_ADDRESS << 10) | (slot << 24), NULL) != CC_SUCCESS) {
        kprintf("usb: port %d adres atanamadı\n", root_port);
        command(h, 0, (TRB_DISABLE_SLOT << 10) | (slot << 24), NULL);
        h->dcbaa[slot] = 0;
        return;
    }
    d->used = true;
    h->slot_dev[slot] = d;

    // Aygıt tanımlayıcısı: önce 8 bayt (ep0 paket boyunu öğrenmek için)
    if (control(d, 0x80, 6, 0x0100, 0, 8) != CC_SUCCESS) { kprintf("usb: tanımlayıcı okunamadı\n"); return; }
    int real_mps = speed >= 4 ? (1 << d->buf[7]) : d->buf[7];
    if (real_mps && real_mps != mps0) {
        memset(d->in, 0, (size_t)h->csz * 3);
        in_ctx(d, 0)[1] = 0x2;                     // sadece ep0'ı değerlendir
        e0 = in_ctx(d, 2);
        e0[1] = (3u << 1) | (4u << 3) | ((uint32_t)real_mps << 16);
        command(h, d->in_phys, (TRB_EVALUATE << 10) | (slot << 24), NULL);
    }
    if (control(d, 0x80, 6, 0x0100, 0, 18) != CC_SUCCESS) return;
    d->dev_class = d->buf[4];
    d->vendor = (uint16_t)(d->buf[8] | d->buf[9] << 8);
    d->product = (uint16_t)(d->buf[10] | d->buf[11] << 8);
    // Yapılandırma tanımlayıcısı: önce başlık, sonra tamamı
    if (control(d, 0x80, 6, 0x0200, 0, 9) != CC_SUCCESS) return;
    uint16_t total = (uint16_t)(d->buf[2] | d->buf[3] << 8);
    if (total > 1024) total = 1024;
    if (control(d, 0x80, 6, 0x0200, 0, total) != CC_SUCCESS) return;
    d->config_value = d->buf[5];
    if (control(d, 0x00, 9, d->config_value, 0, 0) != CC_SUCCESS) {   // SET_CONFIGURATION
        kprintf("usb: yapılandırma seçilemedi\n");
        return;
    }
    if (d->dev_class == 9) hub_setup(d);
    else hid_setup(d);
}

// Kök porttaki aygıtı hazırla: USB 2 portu reset ister, USB 3 portu kendiliğinden etkinleşir
static void enumerate(struct xhci *h, int port) {
    uint32_t sc = op_read(h, portsc_off(port));
    if (!(sc & 1)) return;
    if (!(sc & 2) && !port_reset(h, port)) {
        kprintf("usb: port %d etkinleştirilemedi\n", port);
        return;
    }
    sc = op_read(h, portsc_off(port));
    setup_device(h, port, (int)((sc >> 10) & 0xF), NULL, 0);
}

static void hid_setup(struct usb_dev *d) {
    struct xhci *h = d->hc;
    uint16_t total = (uint16_t)(d->buf[2] | d->buf[3] << 8);
    if (total > 1024) total = 1024;
    // Tanımlayıcıları tara: HID boot arayüzü (sınıf 3, alt sınıf 1) + ilk kesme IN uç noktası
    struct { int kind, iface, ep, mps, interval; } found[2];
    int n = 0, cur_kind = 0, cur_iface = 0;
    for (uint16_t i = 0; i + 2 <= total && d->buf[i] >= 2; i += d->buf[i]) {
        uint8_t *p = d->buf + i;
        if (p[1] == 4) {                           // arayüz
            cur_kind = (p[5] == 3 && p[6] == 1 && (p[7] == 1 || p[7] == 2)) ? p[7] : 0;
            cur_iface = p[2];
        } else if (p[1] == 5 && cur_kind && n < 2) {   // uç nokta
            if ((p[2] & 0x80) && (p[3] & 3) == 3) {
                found[n].kind = cur_kind;
                found[n].iface = cur_iface;
                found[n].ep = p[2] & 0x0F;
                found[n].mps = (p[4] | p[5] << 8) & 0x7FF;
                found[n].interval = p[6];
                n++;
                cur_kind = 0;
            }
        }
    }
    if (!n) return;

    memset(d->in, 0, PAGE_SIZE);
    uint32_t add = 1, max_dci = 1;
    for (int k = 0; k < n; k++) {
        struct hid_ep *e = &d->hid[k];
        void *v;
        e->kind = found[k].kind;
        e->iface = found[k].iface;
        e->dci = found[k].ep * 2 + 1;
        e->mps = found[k].mps > 64 ? 64 : (found[k].mps ? found[k].mps : 8);
        e->buf_phys = alloc_page(&v); e->buf = v;
        if (!e->buf_phys || !ring_init(&e->ring)) return;
        add |= 1u << e->dci;
        if ((uint32_t)e->dci > max_dci) max_dci = (uint32_t)e->dci;
        uint32_t *c = in_ctx(d, 1 + e->dci);
        c[0] = ep_interval(d->speed, (uint8_t)found[k].interval) << 16;
        c[1] = (3u << 1) | (7u << 3) | ((uint32_t)found[k].mps << 16);   // tip 7: kesme IN
        c[2] = (uint32_t)e->ring.phys | 1;
        c[3] = (uint32_t)(e->ring.phys >> 32);
        c[4] = (uint32_t)found[k].mps | ((uint32_t)found[k].mps << 16);
    }
    in_ctx(d, 0)[1] = add;
    fill_slot(d, in_ctx(d, 1), max_dci);
    if (command(h, d->in_phys, (TRB_CONFIG_EP << 10) | ((uint32_t)d->slot << 24), NULL) != CC_SUCCESS) {
        kprintf("usb: uç noktalar yapılandırılamadı\n");
        return;
    }
    for (int k = 0; k < n; k++) {
        struct hid_ep *e = &d->hid[k];
        control(d, 0x21, 0x0B, 0, (uint16_t)e->iface, 0);      // SET_PROTOCOL: boot
        if (e->kind == 1) control(d, 0x21, 0x0A, 0, (uint16_t)e->iface, 0);   // SET_IDLE: sadece değişince
        d->nhid = k + 1;
        hid_queue(d, e);
        if (e->kind == 2) ui_mouse_present();
        klog_ok("USB %s: port %d%s, %s (%04x:%04x)", e->kind == 1 ? "klavye" : "fare",
                d->port, d->parent ? " (hub arkasında)" : "", speed_name(d->speed), d->vendor, d->product);
    }
}

// ---- hub ---------------------------------------------------------------------
// Hub'ın portları kesme uç noktası yerine birkaç yüz ms'de bir GET_STATUS ile yoklanır.
// Sadece USB 2 hub'ları: USB 3 hub'ları klavye/fare için zaten ayrı bir USB 2 hub'ı da sunar.

#define HUB_PORT_CONNECTION 0
#define HUB_PORT_RESET      4
#define HUB_PORT_POWER      8
#define HUB_C_CONNECTION    16
#define HUB_C_ENABLE        17
#define HUB_C_RESET         20

static bool hub_port_status(struct usb_dev *hub, int port, uint16_t *status, uint16_t *change) {
    if (control(hub, 0xA3, 0, 0, (uint16_t)port, 4) != CC_SUCCESS) return false;
    *status = (uint16_t)(hub->buf[0] | hub->buf[1] << 8);
    *change = (uint16_t)(hub->buf[2] | hub->buf[3] << 8);
    return true;
}
static void hub_feature(struct usb_dev *hub, bool set, uint16_t feature, int port) {
    control(hub, 0x23, set ? 3 : 1, feature, (uint16_t)port, 0);
}

static void hub_setup(struct usb_dev *d) {
    struct xhci *h = d->hc;
    d->hub = true;
    if (d->speed >= 4) {
        kprintf("usb: port %d: USB 3 hub (%04x:%04x) - sadece USB 2 tarafı kullanılır\n", d->port, d->vendor, d->product);
        return;
    }
    if (d->depth >= 4) { kprintf("usb: hub zinciri çok derin\n"); return; }
    if (control(d, 0xA0, 6, 0x2900, 0, 9) != CC_SUCCESS) { kprintf("usb: hub tanımlayıcısı okunamadı\n"); return; }
    int ports = d->buf[2];
    int power_ms = d->buf[5] * 2;
    if (ports > 15) ports = 15;
    d->hub_ports = (uint8_t)ports;

    // Denetleyiciye bunun bir hub olduğunu söyle (yavaş aygıtların TT üzerinden yönlendirilmesi için)
    memset(d->in, 0, (size_t)h->csz * 2);
    in_ctx(d, 0)[1] = 1;
    fill_slot(d, in_ctx(d, 1), 1);
    uint32_t cc = command(h, d->in_phys, (TRB_EVALUATE << 10) | ((uint32_t)d->slot << 24), NULL);
    if (cc != CC_SUCCESS) {                        // bazı denetleyiciler bunu Configure Endpoint ile ister
        memset(d->in, 0, (size_t)h->csz * 2);
        in_ctx(d, 0)[1] = 1;
        fill_slot(d, in_ctx(d, 1), 1);
        command(h, d->in_phys, (TRB_CONFIG_EP << 10) | ((uint32_t)d->slot << 24), NULL);
    }
    for (int p = 1; p <= ports; p++) hub_feature(d, true, HUB_PORT_POWER, p);
    sleep_ms((uint64_t)(power_ms < 100 ? 100 : power_ms));
    klog_ok("USB hub: port %d%s, %d port, %s (%04x:%04x)", d->port, d->parent ? " (hub arkasında)" : "",
            ports, speed_name(d->speed), d->vendor, d->product);
    d->hub_ready = true;
    d->hub_next_poll = 0;                          // ilk yoklamada bağlı aygıtlar sayılır
}

static void disconnect_dev(struct usb_dev *d);

static struct usb_dev *hub_child(struct usb_dev *hub, int port) {
    for (int i = 0; i < MAX_DEVS; i++)
        if (devs[i].used && devs[i].parent == hub && devs[i].parent_port == port) return &devs[i];
    return NULL;
}

static void hub_poll(struct usb_dev *hub) {
    if (!hub->hub_ready || timer_ticks() < hub->hub_next_poll) return;
    hub->hub_next_poll = timer_ticks() + 250;
    for (int p = 1; p <= hub->hub_ports; p++) {
        uint16_t st, ch;
        if (!hub_port_status(hub, p, &st, &ch)) return;    // hub söküldü
        if (ch & 1) hub_feature(hub, false, HUB_C_CONNECTION, p);
        if (ch & 2) hub_feature(hub, false, HUB_C_ENABLE, p);
        struct usb_dev *child = hub_child(hub, p);
        bool connected = st & (1u << HUB_PORT_CONNECTION);
        if (child && (!connected || (ch & 1))) { disconnect_dev(child); child = NULL; }
        if (!connected || child) continue;
        if (hub->failed_ports & (1u << p)) { if (!(ch & 1)) continue; hub->failed_ports &= ~(1u << p); }

        sleep_ms(100);                             // USB: takıldıktan sonra dengelenme süresi
        hub_feature(hub, true, HUB_PORT_RESET, p);
        bool ok = false;
        for (int i = 0; i < 50; i++) {
            sleep_ms(10);
            if (!hub_port_status(hub, p, &st, &ch)) return;
            if ((ch & (1u << 4)) && !(st & (1u << HUB_PORT_RESET))) { ok = (st & 2) != 0; break; }
        }
        hub_feature(hub, false, HUB_C_RESET, p);
        if (!ok) { hub->failed_ports |= 1u << p; kprintf("usb: hub portu %d etkinleşmedi\n", p); continue; }
        sleep_ms(10);
        int speed = (st & (1u << 9)) ? 2 : (st & (1u << 10)) ? 3 : 1;
        int before = 0;
        for (int i = 0; i < MAX_DEVS; i++) before += devs[i].used;
        setup_device(hub->hc, hub->port, speed, hub, p);
        int after = 0;
        for (int i = 0; i < MAX_DEVS; i++) after += devs[i].used;
        if (after == before) hub->failed_ports |= 1u << p;   // tekrar tekrar denemesin
    }
}

// Aygıtı (hub ise arkasındakilerle birlikte) sistemden çıkarır
static void disconnect_dev(struct usb_dev *d) {
    struct xhci *h = d->hc;
    for (int i = 0; i < MAX_DEVS; i++)
        if (devs[i].used && devs[i].parent == d) disconnect_dev(&devs[i]);
    // Basılı kalmış tuşları bırak (aksi halde Shift/Ctrl takılı kalırdı)
    for (int k = 0; k < d->nhid; k++) {
        struct hid_ep *e = &d->hid[k];
        if (e->kind != 1) continue;
        uint8_t none[8] = { 0 };
        keyboard_report(e, none, 8);
    }
    h->slot_dev[d->slot] = NULL;
    command(h, 0, (TRB_DISABLE_SLOT << 10) | ((uint32_t)d->slot << 24), NULL);
    h->dcbaa[d->slot] = 0;
    kprintf("usb: %04x:%04x çıkarıldı\n", d->vendor, d->product);
    d->used = false;                               // (sayfalar sızar; tak-çıkar seyrek)
}

static void disconnect(struct xhci *h, int port) {
    for (int i = 0; i < MAX_DEVS; i++)
        if (devs[i].used && devs[i].hc == h && devs[i].port == port && !devs[i].parent)
            disconnect_dev(&devs[i]);
}

static bool port_has_dev(struct xhci *h, int port) {
    for (int i = 0; i < MAX_DEVS; i++)
        if (devs[i].used && devs[i].hc == h && devs[i].port == port && !devs[i].parent) return true;
    return false;
}

static void handle_ports(struct xhci *h) {
    uint32_t pend = h->port_pending;
    if (!pend) return;
    h->port_pending = 0;
    for (int p = 1; p <= h->max_ports && p <= 32; p++) {
        if (!(pend & (1u << (p - 1)))) continue;
        uint32_t off = portsc_off(p), sc = op_read(h, off);
        op_write(h, off, (sc & ~((1u << 1) | 0x00FF0000u)) | (sc & 0x00FE0000u));   // değişimleri onayla
        bool present = sc & 1;
        if (!present && port_has_dev(h, p)) disconnect(h, p);
        else if (present && !port_has_dev(h, p) && (sc & (1u << 17))) { sleep_ms(50); enumerate(h, p); }
    }
}

static void usb_task(void *arg) {
    (void)arg;
    for (;;) {
        for (int i = 0; i < hc_count; i++) {
            poll_events(&hcs[i]);
            handle_ports(&hcs[i]);
        }
        for (int i = 0; i < MAX_DEVS; i++) {
            if (!devs[i].used) continue;
            if (devs[i].hub) hub_poll(&devs[i]);
            for (int k = 0; k < devs[i].nhid; k++)
                if (devs[i].hid[k].kind == 1) keyboard_repeat(&devs[i].hid[k]);
        }
        task_sleep_ms(2);
    }
}

// ---- denetleyici kurulumu ------------------------------------------------------

// Firmware'den (BIOS) sahipliği al: aksi halde BIOS denetleyiciyi SMI ile kullanmaya devam eder
static void bios_handoff(struct xhci *h, uint32_t hccparams1) {
    uint32_t off = (hccparams1 >> 16) * 4;
    for (int guard = 0; off && guard < 64; guard++) {
        volatile uint32_t *cap = (volatile uint32_t *)(h->base + off);
        uint32_t v = cap[0];
        if ((v & 0xFF) == 1) {                     // USB Legacy Support
            cap[0] = v | (1u << 24);               // işletim sistemi sahip
            for (int i = 0; i < 1000 && (cap[0] & (1u << 16)); i++) sleep_ms(1);
            if (cap[0] & (1u << 16)) klog_warn("usb: BIOS denetleyiciyi bırakmadı");
            cap[0] = (cap[0] & ~(1u << 16)) | (1u << 24);
            cap[1] = (cap[1] & 0x000E1FEEu) | 0xE0000000u;   // SMI'ları kapat, olayları temizle
            return;
        }
        uint32_t next = (v >> 8) & 0xFF;
        if (!next) return;
        off += next * 4;
    }
}

static bool hc_init(struct xhci *h, const struct pci_device *pci) {
    h->pci = pci;
    pci_enable_bus_master(pci);
    uint32_t bar0 = pci_read32(pci, 0x10);
    uint64_t phys = bar0 & ~0xFULL;
    if ((bar0 & 0x6) == 0x4) phys |= (uint64_t)pci_read32(pci, 0x14) << 32;
    h->base = vmm_map_mmio(phys, 0x10000);
    if (!h->base) return false;

    // Intel 7/8/9 serisi: portlar açılışta eski EHCI'ye yönlendirilmiş olabilir; xHCI'ye al
    static const uint16_t intel_switch[] = { 0x1E31, 0x8C31, 0x9C31, 0x9CB1, 0x8CB1, 0x9D2F };
    if (pci->vendor == 0x8086)
        for (size_t i = 0; i < sizeof intel_switch / sizeof *intel_switch; i++)
            if (pci->device == intel_switch[i]) {
                pci_write32(pci, 0xD8, pci_read32(pci, 0xDC));
                pci_write32(pci, 0xD0, pci_read32(pci, 0xD4));
            }

    uint8_t caplen = h->base[0];
    uint32_t hcs1 = *(volatile uint32_t *)(h->base + 4);
    uint32_t hcs2 = *(volatile uint32_t *)(h->base + 8);
    uint32_t hcc1 = *(volatile uint32_t *)(h->base + 0x10);
    uint32_t dboff = *(volatile uint32_t *)(h->base + 0x14) & ~3u;
    uint32_t rtsoff = *(volatile uint32_t *)(h->base + 0x18) & ~0x1Fu;
    h->op = (volatile uint32_t *)(h->base + caplen);
    h->rt = (volatile uint32_t *)(h->base + rtsoff);
    h->db = (volatile uint32_t *)(h->base + dboff);
    h->max_slots = (int)(hcs1 & 0xFF);
    if (h->max_slots > MAX_SLOTS) h->max_slots = MAX_SLOTS;
    h->max_ports = (int)(hcs1 >> 24);
    h->csz = (hcc1 & (1u << 2)) ? 64 : 32;

    bios_handoff(h, hcc1);

    // Durdur ve sıfırla
    op_write(h, USBCMD, op_read(h, USBCMD) & ~1u);
    for (int i = 0; i < 100 && !(op_read(h, USBSTS) & 1); i++) sleep_ms(1);
    op_write(h, USBCMD, 1u << 1);
    for (int i = 0; i < 1000 && (op_read(h, USBCMD) & (1u << 1)); i++) sleep_ms(1);
    for (int i = 0; i < 1000 && (op_read(h, USBSTS) & (1u << 11)); i++) sleep_ms(1);
    if (op_read(h, USBSTS) & (1u << 11)) return false;

    op_write(h, CONFIG, (uint32_t)h->max_slots);
    void *v;
    uint64_t dcbaa_phys = alloc_page(&v);
    h->dcbaa = v;
    if (!dcbaa_phys || !ring_init(&h->cmd)) return false;

    // Karalama tamponları (scratchpad): denetleyicinin kendi iç kullanımı için
    uint32_t scratch = ((hcs2 >> 27) & 0x1F) | (((hcs2 >> 21) & 0x1F) << 5);
    if (scratch) {
        uint64_t *arr;
        uint64_t arr_phys = alloc_page((void **)&arr);
        if (!arr_phys) return false;
        for (uint32_t i = 0; i < scratch && i < 512; i++) {
            arr[i] = alloc_page(&v);
            if (!arr[i]) return false;
        }
        h->dcbaa[0] = arr_phys;
    }
    op_write64(h, DCBAAP, dcbaa_phys);
    op_write64(h, CRCR, h->cmd.phys | 1);

    // Olay halkası: tek segment
    h->ev_phys = alloc_page(&v);
    h->ev = v;
    uint64_t *erst;
    uint64_t erst_phys = alloc_page((void **)&erst);
    if (!h->ev_phys || !erst_phys) return false;
    erst[0] = h->ev_phys;
    erst[1] = RING_TRBS;
    h->ev_idx = 0;
    h->ev_cycle = 1;
    ir_write(h, 0x08, 1);                          // ERSTSZ
    ir_write64(h, 0x18, h->ev_phys);               // ERDP
    ir_write64(h, 0x10, erst_phys);                // ERSTBA (en son)

    op_write(h, USBCMD, 1);                        // çalıştır (kesme yok: yoklama)
    for (int i = 0; i < 100 && (op_read(h, USBSTS) & 1); i++) sleep_ms(1);
    if (op_read(h, USBSTS) & 1) return false;

    // USB 2 portlarına güç verilmesini bekle, sonra bağlı aygıtları say
    sleep_ms(100);
    for (int p = 1; p <= h->max_ports; p++) {
        uint32_t off = portsc_off(p), sc = op_read(h, off);
        if (!(sc & (1u << 9))) { op_write(h, off, 1u << 9); }   // port gücü
    }
    sleep_ms(50);
    for (int p = 1; p <= h->max_ports; p++) {
        uint32_t off = portsc_off(p), sc = op_read(h, off);
        op_write(h, off, (sc & ~((1u << 1) | 0x00FF0000u)) | (sc & 0x00FE0000u));
        if (sc & 1) enumerate(h, p);
    }
    // Hub'ların arkasındakileri de şimdi say (iç içe hub'lar için birkaç tur)
    for (int round = 0; round < 4; round++)
        for (int i = 0; i < MAX_DEVS; i++)
            if (devs[i].used && devs[i].hc == h && devs[i].hub) { devs[i].hub_next_poll = 0; hub_poll(&devs[i]); }
    poll_events(h);
    h->port_pending = 0;                           // sayım sırasında gelen değişiklikler işlendi
    return true;
}

int usb_init(void) {
    for (int i = 0; i < pci_count() && hc_count < MAX_HC; i++) {
        const struct pci_device *d = pci_get(i);
        if (d->class_code != 0x0C || d->subclass != 0x03 || d->prog_if != 0x30) continue;
        struct xhci *h = &hcs[hc_count];
        memset(h, 0, sizeof *h);
        h->index = hc_count;
        if (hc_init(h, d)) {
            klog_ok("xHCI (USB 3) denetleyici %d: %04x:%04x, %d port", hc_count, d->vendor, d->device, h->max_ports);
            hc_count++;
        } else {
            klog_warn("xHCI denetleyici %04x:%04x başlatılamadı", d->vendor, d->device);
        }
    }
    if (hc_count) task_create("usb", usb_task, NULL, false);
    return hc_count;
}

int usb_list(struct usb_dev_info *out, int max) {
    int n = 0;
    for (int i = 0; i < MAX_DEVS && n < max; i++) {
        struct usb_dev *d = &devs[i];
        if (!d->used) continue;
        struct usb_dev_info *o = &out[n++];
        o->controller = d->hc->index;
        o->port = d->port;
        o->slot = d->slot;
        o->speed = speed_name(d->speed);
        o->vendor = d->vendor;
        o->product = d->product;
        o->dev_class = d->dev_class;
        o->hub = d->hub;
        o->keyboard = o->mouse = false;
        for (int k = 0; k < d->nhid; k++) {
            if (d->hid[k].kind == 1) o->keyboard = true;
            if (d->hid[k].kind == 2) o->mouse = true;
        }
    }
    return n;
}

void usb_stats(uint64_t *k, uint64_t *m) { *k = kbd_reports; *m = mouse_reports; }
