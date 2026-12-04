// Ağ yığını çekirdeği: Ethernet çerçeve dağıtımı, ARP, IPv4, ICMP ve UDP.
// Gelen paketler "net" görevinde işlenir (kart 1 ms'de bir yoklanır).
#include <stddef.h>
#include "net.h"
#include "sched.h"
#include "timer.h"
#include "mm.h"
#include "kprintf.h"

static struct nic_ops nic;   // bulunan ağ kartının sürücüsü

struct net_config net_cfg;

static struct task *net_task_ptr;   // gelen paketleri işleyen görev

static const uint8_t BROADCAST_MAC[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

struct eth_hdr { uint8_t dst[6], src[6]; uint16_t type; } __attribute__((packed));

struct arp_pkt {
    uint16_t htype, ptype;
    uint8_t hlen, plen;
    uint16_t op;
    uint8_t sha[6];
    ip4_t spa;
    uint8_t tha[6];
    ip4_t tpa;
} __attribute__((packed));

struct ip_hdr {
    uint8_t ver_ihl, tos;
    uint16_t total_len, id, frag;
    uint8_t ttl, proto;
    uint16_t checksum;
    ip4_t src, dst;
} __attribute__((packed));

struct icmp_hdr {
    uint8_t type, code;
    uint16_t checksum, id, seq;
} __attribute__((packed));

struct udp_hdr { uint16_t src_port, dst_port, len, checksum; } __attribute__((packed));

// ---- yardımcılar ---------------------------------------------------------------

uint16_t net_checksum(const void *data, size_t len, uint32_t sum) {
    const uint8_t *p = data;
    for (size_t i = 0; i + 1 < len; i += 2) sum += (uint32_t)(p[i] << 8 | p[i + 1]);
    if (len & 1) sum += (uint32_t)p[len - 1] << 8;
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return htons((uint16_t)~sum);
}

void net_format_ip(ip4_t ip, char *buf) {
    const uint8_t *b = (const uint8_t *)&ip;
    ksnprintf(buf, 16, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
}

bool net_parse_ip(const char *s, ip4_t *out) {
    uint8_t b[4];
    for (int i = 0; i < 4; i++) {
        if (*s < '0' || *s > '9') return false;
        uint32_t v = 0;
        while (*s >= '0' && *s <= '9') v = v * 10 + (uint32_t)(*s++ - '0');
        if (v > 255) return false;
        b[i] = (uint8_t)v;
        if (i < 3 && *s++ != '.') return false;
    }
    if (*s) return false;
    *out = IP4(b[0], b[1], b[2], b[3]);
    return true;
}

bool net_lookup(const char *host, ip4_t *out) {
    if (net_parse_ip(host, out)) return true;
    return dns_resolve(host, out, 3000);
}

static bool mac_eq(const uint8_t *a, const uint8_t *b) {
    for (int i = 0; i < 6; i++) if (a[i] != b[i]) return false;
    return true;
}

static bool eth_send(const uint8_t dst[6], uint16_t type, const void *payload, size_t len) {
    uint8_t frame[1514];
    if (len > sizeof frame - sizeof(struct eth_hdr)) return false;
    struct eth_hdr *e = (struct eth_hdr *)frame;
    for (int i = 0; i < 6; i++) { e->dst[i] = dst[i]; e->src[i] = net_cfg.mac[i]; }
    e->type = htons(type);
    for (size_t i = 0; i < len; i++) frame[sizeof *e + i] = ((const uint8_t *)payload)[i];
    return nic.send && nic.send(frame, sizeof *e + len);
}

// ---- ARP -----------------------------------------------------------------------

#define ARP_ENTRIES 16
static struct { ip4_t ip; uint8_t mac[6]; bool valid; } arp_cache[ARP_ENTRIES];
static int arp_next;

static void arp_store(ip4_t ip, const uint8_t mac[6]) {
    int slot = -1;
    for (int i = 0; i < ARP_ENTRIES; i++) if (arp_cache[i].valid && arp_cache[i].ip == ip) slot = i;
    if (slot < 0) { slot = arp_next; arp_next = (arp_next + 1) % ARP_ENTRIES; }
    arp_cache[slot].ip = ip;
    for (int i = 0; i < 6; i++) arp_cache[slot].mac[i] = mac[i];
    arp_cache[slot].valid = true;
}

static void arp_send(uint16_t op, const uint8_t tha[6], ip4_t tpa) {
    struct arp_pkt a = {
        .htype = htons(1), .ptype = htons(ETH_TYPE_IP), .hlen = 6, .plen = 4, .op = htons(op),
        .spa = net_cfg.ip, .tpa = tpa,
    };
    for (int i = 0; i < 6; i++) { a.sha[i] = net_cfg.mac[i]; a.tha[i] = op == 1 ? 0 : tha[i]; }
    eth_send(op == 1 ? BROADCAST_MAC : tha, ETH_TYPE_ARP, &a, sizeof a);
}

static void arp_input(const uint8_t *data, size_t len) {
    if (len < sizeof(struct arp_pkt)) return;
    const struct arp_pkt *a = (const void *)data;
    if (ntohs(a->ptype) != ETH_TYPE_IP || a->plen != 4) return;
    arp_store(a->spa, a->sha);
    // Bize sorulduysa cevap ver
    if (ntohs(a->op) == 1 && net_cfg.configured && a->tpa == net_cfg.ip) arp_send(2, a->sha, a->spa);
}

bool arp_resolve(ip4_t ip, uint8_t mac[6], uint64_t timeout_ms) {
    if (ip == 0xFFFFFFFF) { for (int i = 0; i < 6; i++) mac[i] = 0xFF; return true; }
    uint64_t end = timer_ticks() + timeout_ms * TIMER_HZ / 1000, next_try = 0;
    while (timer_ticks() < end) {
        for (int i = 0; i < ARP_ENTRIES; i++) {
            if (arp_cache[i].valid && arp_cache[i].ip == ip) {
                for (int k = 0; k < 6; k++) mac[k] = arp_cache[i].mac[k];
                return true;
            }
        }
        if (timer_ticks() >= next_try) {     // 300 ms'de bir yeniden sor
            arp_send(1, NULL, ip);
            next_try = timer_ticks() + 300 * TIMER_HZ / 1000;
        }
        // net görevi ARP cevabını kendisi işleyeceği için beklerse kilitlenir: sadece sor, bekleme
        if (task_current() == net_task_ptr) return false;
        task_sleep_ms(5);
    }
    return false;
}

// ---- IPv4 ----------------------------------------------------------------------

static uint16_t ip_id;

bool ip_send(ip4_t dst, uint8_t proto, const void *payload, size_t len) {
    uint8_t pkt[1500];
    if (len > sizeof pkt - sizeof(struct ip_hdr)) return false;
    struct ip_hdr *h = (struct ip_hdr *)pkt;
    *h = (struct ip_hdr){
        .ver_ihl = 0x45, .total_len = htons((uint16_t)(sizeof *h + len)), .id = htons(ip_id++),
        .frag = htons(0x4000), .ttl = 64, .proto = proto, .src = net_cfg.ip, .dst = dst,
    };
    h->checksum = net_checksum(h, sizeof *h, 0);
    for (size_t i = 0; i < len; i++) pkt[sizeof *h + i] = ((const uint8_t *)payload)[i];

    // Aynı alt ağda değilse ağ geçidine gönder
    uint8_t mac[6];
    bool broadcast = dst == 0xFFFFFFFF;
    ip4_t hop = broadcast || (dst & net_cfg.mask) == (net_cfg.ip & net_cfg.mask) ? dst : net_cfg.gateway;
    if (!broadcast && !arp_resolve(hop, mac, 2000)) return false;
    return eth_send(broadcast ? BROADCAST_MAC : mac, ETH_TYPE_IP, pkt, sizeof *h + len);
}

// ---- ICMP ----------------------------------------------------------------------

static volatile uint16_t ping_wait_seq;
static volatile bool ping_got;

static void icmp_input(ip4_t src, const uint8_t *data, size_t len) {
    if (len < sizeof(struct icmp_hdr)) return;
    const struct icmp_hdr *h = (const void *)data;
    if (h->type == 8) {                          // yankı isteği -> yanıtla
        uint8_t reply[1480];
        if (len > sizeof reply) return;
        for (size_t i = 0; i < len; i++) reply[i] = data[i];
        struct icmp_hdr *r = (struct icmp_hdr *)reply;
        r->type = 0;
        r->checksum = 0;
        r->checksum = net_checksum(reply, len, 0);
        ip_send(src, IP_PROTO_ICMP, reply, len);
    } else if (h->type == 0 && ntohs(h->id) == 0xA4A4 && ntohs(h->seq) == ping_wait_seq) {
        ping_got = true;                         // beklediğimiz yankı
    }
}

int64_t icmp_ping(ip4_t dst, uint16_t seq, uint64_t timeout_ms) {
    uint8_t pkt[sizeof(struct icmp_hdr) + 32];
    struct icmp_hdr *h = (struct icmp_hdr *)pkt;
    *h = (struct icmp_hdr){ .type = 8, .id = htons(0xA4A4), .seq = htons(seq) };
    for (size_t i = sizeof *h; i < sizeof pkt; i++) pkt[i] = (uint8_t)('a' + i % 26);
    h->checksum = net_checksum(pkt, sizeof pkt, 0);
    ping_got = false;
    ping_wait_seq = seq;
    uint64_t start = timer_ticks();
    if (!ip_send(dst, IP_PROTO_ICMP, pkt, sizeof pkt)) return -1;
    while (!ping_got) {
        if (timer_ticks() - start > timeout_ms * TIMER_HZ / 1000) return -1;
        task_sleep_ms(1);
    }
    return (int64_t)((timer_ticks() - start) * 1000 / TIMER_HZ);
}

// ---- UDP -----------------------------------------------------------------------

#define UDP_BINDINGS 8
static struct { uint16_t port; udp_handler_t fn; void *ctx; } udp_binds[UDP_BINDINGS];
static uint16_t next_ephemeral = 49152;
// İşleyici çalışırken unbind beklesin (işleyiciler çağıranın stack'indeki veriye yazabilir)
static struct rmutex udp_mutex;

uint16_t udp_ephemeral_port(void) {
    uint16_t p = next_ephemeral++;
    if (next_ephemeral == 0) next_ephemeral = 49152;
    return p;
}

bool udp_bind(uint16_t port, udp_handler_t fn, void *ctx) {
    rmutex_lock(&udp_mutex);
    bool ok = false;
    for (int i = 0; i < UDP_BINDINGS && !ok; i++) {
        if (!udp_binds[i].fn) { udp_binds[i].port = port; udp_binds[i].ctx = ctx; udp_binds[i].fn = fn; ok = true; }
    }
    rmutex_unlock(&udp_mutex);
    return ok;
}

void udp_unbind(uint16_t port) {
    rmutex_lock(&udp_mutex);
    for (int i = 0; i < UDP_BINDINGS; i++) if (udp_binds[i].fn && udp_binds[i].port == port) udp_binds[i].fn = NULL;
    rmutex_unlock(&udp_mutex);
}

bool udp_send(ip4_t dst, uint16_t sport, uint16_t dport, const void *data, size_t len) {
    uint8_t pkt[1472];
    if (len > sizeof pkt - sizeof(struct udp_hdr)) return false;
    struct udp_hdr *h = (struct udp_hdr *)pkt;
    *h = (struct udp_hdr){ htons(sport), htons(dport), htons((uint16_t)(sizeof *h + len)), 0 };  // sağlama toplamı isteğe bağlı
    for (size_t i = 0; i < len; i++) pkt[sizeof *h + i] = ((const uint8_t *)data)[i];
    return ip_send(dst, IP_PROTO_UDP, pkt, sizeof *h + len);
}

void udp_input(ip4_t src, const uint8_t *data, size_t len) {
    if (len < sizeof(struct udp_hdr)) return;
    const struct udp_hdr *h = (const void *)data;
    uint16_t dport = ntohs(h->dst_port), ulen = ntohs(h->len);
    if (ulen < sizeof *h || ulen > len) return;
    rmutex_lock(&udp_mutex);
    for (int i = 0; i < UDP_BINDINGS; i++)
        if (udp_binds[i].fn && udp_binds[i].port == dport)
            udp_binds[i].fn(src, ntohs(h->src_port), data + sizeof *h, ulen - sizeof *h, udp_binds[i].ctx);
    rmutex_unlock(&udp_mutex);
}

// ---- gelen çerçeveler -----------------------------------------------------------

static void ip_input(const uint8_t *data, size_t len) {
    if (len < sizeof(struct ip_hdr)) return;
    const struct ip_hdr *h = (const void *)data;
    size_t ihl = (h->ver_ihl & 0x0F) * 4u, total = ntohs(h->total_len);
    if ((h->ver_ihl >> 4) != 4 || ihl < 20 || total > len || total < ihl) return;
    if (net_checksum(h, ihl, 0) != 0) return;               // bozuk başlık
    if (ntohs(h->frag) & 0x3FFF) return;                    // parçalı paketleri desteklemiyoruz
    bool for_us = !net_cfg.configured || h->dst == net_cfg.ip || h->dst == 0xFFFFFFFF;
    if (!for_us) return;
    const uint8_t *payload = data + ihl;
    size_t plen = total - ihl;
    switch (h->proto) {
    case IP_PROTO_ICMP: icmp_input(h->src, payload, plen); break;
    case IP_PROTO_UDP:  udp_input(h->src, payload, plen); break;
    case IP_PROTO_TCP:  tcp_input(h->src, payload, plen); break;
    }
}

static void frame_input(const uint8_t *frame, size_t len) {
    const struct eth_hdr *e = (const void *)frame;
    if (!mac_eq(e->dst, net_cfg.mac) && !mac_eq(e->dst, BROADCAST_MAC)) return;
    switch (ntohs(e->type)) {
    case ETH_TYPE_ARP: arp_input(frame + sizeof *e, len - sizeof *e); break;
    case ETH_TYPE_IP:  ip_input(frame + sizeof *e, len - sizeof *e); break;
    }
}

static void net_task(void *arg) {
    (void)arg;
    for (;;) {
        nic.poll(frame_input);
        task_sleep_ms(1);
    }
}

bool net_init(void) {
    if (!e1000_init(&nic) && !rtl8139_init(&nic) && !rtl8169_init(&nic)) return false;
    net_task_ptr = task_create("net", net_task, NULL, false);
    return dhcp_configure(4000);
}
