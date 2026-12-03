// DHCP istemcisi: DISCOVER -> OFFER -> REQUEST -> ACK ile IP, alt ağ maskesi, ağ geçidi ve DNS alır.
#include <stddef.h>
#include "net.h"
#include "sched.h"
#include "timer.h"
#include "kprintf.h"

struct dhcp_msg {
    uint8_t op, htype, hlen, hops;
    uint32_t xid;
    uint16_t secs, flags;
    ip4_t ciaddr, yiaddr, siaddr, giaddr;
    uint8_t chaddr[16];
    uint8_t sname[64], file[128];
    uint32_t magic;
    uint8_t options[312];
} __attribute__((packed));

#define DHCP_DISCOVER 1
#define DHCP_OFFER    2
#define DHCP_REQUEST  3
#define DHCP_ACK      5
#define DHCP_NAK      6

static volatile struct {
    uint32_t xid;
    int stage;                  // 0 bekliyor, OFFER/ACK geldi
    ip4_t offered, server, mask, router, dns;
    bool nak;
} st;

static void dhcp_handler(ip4_t src, uint16_t sport, const uint8_t *data, size_t len, void *ctx) {
    (void)src; (void)sport; (void)ctx;
    const struct dhcp_msg *m = (const void *)data;
    if (len < offsetof(struct dhcp_msg, options) || m->op != 2 || m->xid != st.xid ||
        m->magic != htonl(0x63825363)) return;
    int type = 0;
    ip4_t server = 0, mask = 0, router = 0, dns = 0;
    const uint8_t *o = m->options, *end = data + len;
    while (o < end && *o != 255) {
        if (*o == 0) { o++; continue; }
        if (o + 2 > end || o + 2 + o[1] > end) break;
        uint8_t code = o[0], olen = o[1];
        const uint8_t *v = o + 2;
        if (code == 53 && olen >= 1) type = v[0];
        if (code == 54 && olen >= 4) server = *(const ip4_t *)v;
        if (code == 1 && olen >= 4) mask = *(const ip4_t *)v;
        if (code == 3 && olen >= 4) router = *(const ip4_t *)v;
        if (code == 6 && olen >= 4) dns = *(const ip4_t *)v;
        o += 2 + olen;
    }
    if (type == DHCP_OFFER && st.stage == 0) {
        st.offered = m->yiaddr;
        st.server = server;
        st.stage = DHCP_OFFER;
    } else if (type == DHCP_ACK && st.stage == DHCP_OFFER) {
        st.offered = m->yiaddr;
        st.mask = mask;
        st.router = router;
        st.dns = dns;
        st.stage = DHCP_ACK;
    } else if (type == DHCP_NAK) {
        st.nak = true;
    }
}

static void send_msg(int type) {
    struct dhcp_msg m = { .op = 1, .htype = 1, .hlen = 6, .xid = st.xid, .flags = htons(0x8000),
                          .magic = htonl(0x63825363) };
    for (int i = 0; i < 6; i++) m.chaddr[i] = net_cfg.mac[i];
    uint8_t *o = m.options;
    *o++ = 53; *o++ = 1; *o++ = (uint8_t)type;             // mesaj türü
    *o++ = 12; *o++ = 6;                                    // ana makine adı
    const char *name = "ankaos";
    for (int i = 0; i < 6; i++) *o++ = (uint8_t)name[i];
    *o++ = 55; *o++ = 3; *o++ = 1; *o++ = 3; *o++ = 6;      // istenenler: maske, ağ geçidi, DNS
    if (type == DHCP_REQUEST) {
        *o++ = 50; *o++ = 4;                                // istenen IP
        for (int i = 0; i < 4; i++) *o++ = ((const uint8_t *)&st.offered)[i];
        *o++ = 54; *o++ = 4;                                // sunucu
        for (int i = 0; i < 4; i++) *o++ = ((const uint8_t *)&st.server)[i];
    }
    *o++ = 255;
    udp_send(0xFFFFFFFF, 68, 67, &m, sizeof m);
}

bool dhcp_configure(uint64_t timeout_ms) {
    st.xid = (uint32_t)(timer_ticks() * 2654435761u) ^ 0xA4A4A4A4u;
    st.stage = 0;
    st.nak = false;
    net_cfg.ip = 0;
    net_cfg.configured = false;
    if (!udp_bind(68, dhcp_handler, NULL)) return false;

    uint64_t end = timer_ticks() + timeout_ms * TIMER_HZ / 1000, next_send = 0;
    while (timer_ticks() < end && st.stage != DHCP_ACK && !st.nak) {
        if (timer_ticks() >= next_send) {              // cevap gelmezse 1 sn'de bir tekrarla
            send_msg(st.stage == DHCP_OFFER ? DHCP_REQUEST : DHCP_DISCOVER);
            next_send = timer_ticks() + TIMER_HZ;
        }
        int before = st.stage;
        task_sleep_ms(5);
        if (st.stage == DHCP_OFFER && before == 0) next_send = 0;   // teklif geldi: hemen iste
    }
    udp_unbind(68);
    if (st.stage != DHCP_ACK) return false;
    net_cfg.ip = st.offered;
    net_cfg.mask = st.mask ? st.mask : IP4(255, 255, 255, 0);
    net_cfg.gateway = st.router;
    net_cfg.dns = st.dns ? st.dns : st.router;
    net_cfg.configured = true;
    return true;
}
