// DNS istemcisi: bir alan adının IPv4 adresini (A kaydı) UDP üzerinden sorar.
#include <stddef.h>
#include "net.h"
#include "sched.h"
#include "timer.h"

struct dns_hdr { uint16_t id, flags, qd, an, ns, ar; } __attribute__((packed));

struct dns_wait {
    uint16_t id;
    volatile bool done;
    volatile bool ok;
    ip4_t addr;
};

// Sıkıştırılmış ya da düz bir adı atlar; yeni konumu döner (hata: NULL)
static const uint8_t *skip_name(const uint8_t *p, const uint8_t *end) {
    while (p < end) {
        if (*p == 0) return p + 1;
        if ((*p & 0xC0) == 0xC0) return p + 2 <= end ? p + 2 : NULL;   // işaretçi
        p += *p + 1;
    }
    return NULL;
}

static void dns_handler(ip4_t src, uint16_t sport, const uint8_t *data, size_t len, void *ctx) {
    (void)src; (void)sport;
    struct dns_wait *w = ctx;
    if (len < sizeof(struct dns_hdr) || w->done) return;
    const struct dns_hdr *h = (const void *)data;
    if (ntohs(h->id) != w->id || !(ntohs(h->flags) & 0x8000)) return;   // bizim sorgunun cevabı mı
    const uint8_t *p = data + sizeof *h, *end = data + len;
    for (int i = 0; i < ntohs(h->qd) && p; i++) p = skip_name(p, end) ? skip_name(p, end) + 4 : NULL;
    for (int i = 0; i < ntohs(h->an) && p && p < end; i++) {
        p = skip_name(p, end);
        if (!p || p + 10 > end) break;
        uint16_t type = (uint16_t)(p[0] << 8 | p[1]), rdlen = (uint16_t)(p[8] << 8 | p[9]);
        p += 10;
        if (p + rdlen > end) break;
        if (type == 1 && rdlen == 4) {      // A kaydı
            w->addr = *(const ip4_t *)p;
            w->ok = true;
            break;
        }
        p += rdlen;                         // CNAME vb.: atla, sonraki cevaba bak
    }
    w->done = true;
}

bool dns_resolve(const char *name, ip4_t *out, uint64_t timeout_ms) {
    if (!net_cfg.configured || !net_cfg.dns) return false;
    uint8_t q[300];
    struct dns_hdr *h = (struct dns_hdr *)q;
    struct dns_wait w = { .id = (uint16_t)(timer_ticks() * 40503u) };
    *h = (struct dns_hdr){ htons(w.id), htons(0x0100), htons(1), 0, 0, 0 };   // özyinelemeli sorgu
    size_t n = sizeof *h;
    // "ornek.com" -> 5 o r n e k 3 c o m 0
    const char *s = name;
    while (*s) {
        const char *dot = s;
        while (*dot && *dot != '.') dot++;
        size_t l = (size_t)(dot - s);
        if (l == 0 || l > 63 || n + l + 6 > sizeof q) return false;
        q[n++] = (uint8_t)l;
        for (size_t i = 0; i < l; i++) q[n++] = (uint8_t)s[i];
        s = *dot ? dot + 1 : dot;
    }
    q[n++] = 0;
    q[n++] = 0; q[n++] = 1;     // tür: A
    q[n++] = 0; q[n++] = 1;     // sınıf: IN

    uint16_t port = udp_ephemeral_port();
    if (!udp_bind(port, dns_handler, &w)) return false;
    uint64_t end = timer_ticks() + timeout_ms * TIMER_HZ / 1000, next_send = 0;
    while (!w.done && timer_ticks() < end) {
        if (timer_ticks() >= next_send) {          // 1 sn'de cevap gelmezse tekrar sor
            udp_send(net_cfg.dns, port, 53, q, n);
            next_send = timer_ticks() + TIMER_HZ;
        }
        task_sleep_ms(2);
    }
    udp_unbind(port);
    if (w.ok) *out = w.addr;
    return w.ok;
}
