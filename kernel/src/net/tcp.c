// TCP istemcisi (sade): üçlü el sıkışma, segment başına onay bekleyen gönderim (stop-and-wait,
// yeniden gönderimli), sıralı alım halka tampona, FIN/RST ile kapanış.
// Sırası bozuk gelen segmentler düşürülür (karşı taraf yeniden gönderir). Pencere ölçekleme,
// seçici onay ve tıkanıklık kontrolü yok; HTTP istekleri ve akış halindeki cevaplar için yeterli.
#include <stddef.h>
#include "net.h"
#include "sched.h"
#include "timer.h"
#include "mm.h"
#include "kprintf.h"

#define TCP_MAX_CONNS 8
#define RX_BUF_SIZE   65536
#define MSS           1400

#define F_FIN 0x01
#define F_SYN 0x02
#define F_RST 0x04
#define F_PSH 0x08
#define F_ACK 0x10

enum { ST_FREE, ST_SYN_SENT, ST_ESTABLISHED, ST_CLOSED };

struct tcp_hdr {
    uint16_t sport, dport;
    uint32_t seq, ack;
    uint8_t off, flags;
    uint16_t window, checksum, urgent;
} __attribute__((packed));

struct tcp_conn {
    int state;
    ip4_t rip;
    uint16_t lport, rport;
    uint32_t snd_una, snd_nxt, rcv_nxt;
    uint8_t *rx;
    size_t rx_head, rx_len;          // halka tampon: okunacak veri rx_head'den başlar
    volatile bool peer_fin, reset;
};

static struct tcp_conn conns[TCP_MAX_CONNS];
static struct rmutex tcp_mutex;
static uint16_t next_port = 40000;

// Sıra numarası karşılaştırması (32 bit taşmasına dayanıklı)
static inline bool seq_lt(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0; }
static inline bool seq_le(uint32_t a, uint32_t b) { return (int32_t)(a - b) <= 0; }

static uint16_t rx_window(struct tcp_conn *c) {
    size_t free = RX_BUF_SIZE - c->rx_len;
    return (uint16_t)(free > 65535 ? 65535 : free);
}

static bool send_segment(struct tcp_conn *c, uint8_t flags, uint32_t seq, const void *data, size_t len) {
    uint8_t pkt[sizeof(struct tcp_hdr) + 4 + MSS];
    size_t opt = (flags & F_SYN) ? 4 : 0;
    if (len > MSS) return false;
    struct tcp_hdr *h = (struct tcp_hdr *)pkt;
    *h = (struct tcp_hdr){
        .sport = htons(c->lport), .dport = htons(c->rport), .seq = htonl(seq),
        .ack = (flags & F_ACK) ? htonl(c->rcv_nxt) : 0,
        .off = (uint8_t)(((sizeof *h + opt) / 4) << 4), .flags = flags, .window = htons(rx_window(c)),
    };
    if (opt) {   // MSS seçeneği
        pkt[sizeof *h] = 2; pkt[sizeof *h + 1] = 4;
        pkt[sizeof *h + 2] = MSS >> 8; pkt[sizeof *h + 3] = MSS & 0xFF;
    }
    for (size_t i = 0; i < len; i++) pkt[sizeof *h + opt + i] = ((const uint8_t *)data)[i];
    size_t total = sizeof *h + opt + len;

    // Sağlama toplamı: sözde başlık (kaynak, hedef, protokol, uzunluk) + segment
    uint32_t sum = 0;
    const uint8_t *s = (const uint8_t *)&net_cfg.ip, *d = (const uint8_t *)&c->rip;
    sum += (uint32_t)(s[0] << 8 | s[1]) + (uint32_t)(s[2] << 8 | s[3]);
    sum += (uint32_t)(d[0] << 8 | d[1]) + (uint32_t)(d[2] << 8 | d[3]);
    sum += IP_PROTO_TCP + (uint32_t)total;
    h->checksum = net_checksum(pkt, total, sum);
    return ip_send(c->rip, IP_PROTO_TCP, pkt, total);
}

void tcp_input(ip4_t src, const uint8_t *seg, size_t len) {
    if (len < sizeof(struct tcp_hdr)) return;
    const struct tcp_hdr *h = (const void *)seg;
    size_t hlen = (size_t)(h->off >> 4) * 4;
    if (hlen < sizeof *h || hlen > len) return;
    uint16_t sport = ntohs(h->sport), dport = ntohs(h->dport);
    uint32_t seq = ntohl(h->seq), ack = ntohl(h->ack);
    const uint8_t *data = seg + hlen;
    size_t dlen = len - hlen;

    rmutex_lock(&tcp_mutex);
    struct tcp_conn *c = NULL;
    for (int i = 0; i < TCP_MAX_CONNS; i++)
        if (conns[i].state != ST_FREE && conns[i].rip == src && conns[i].rport == sport && conns[i].lport == dport)
            c = &conns[i];
    if (!c || c->state == ST_CLOSED) { rmutex_unlock(&tcp_mutex); return; }

    if (h->flags & F_RST) {
        c->reset = true;
        c->state = ST_CLOSED;
    } else if (c->state == ST_SYN_SENT) {
        if ((h->flags & (F_SYN | F_ACK)) == (F_SYN | F_ACK) && ack == c->snd_nxt) {
            c->rcv_nxt = seq + 1;
            c->snd_una = ack;
            c->state = ST_ESTABLISHED;
            send_segment(c, F_ACK, c->snd_nxt, NULL, 0);
        }
    } else {
        if ((h->flags & F_ACK) && seq_lt(c->snd_una, ack) && seq_le(ack, c->snd_nxt)) c->snd_una = ack;
        bool need_ack = false;
        if (dlen > 0) {
            // Kısmen eski veri taşıyan segment (karşı taraf yeniden gönderirken segmentleri birleştirebilir):
            // baştaki zaten alınmış kısmı atla. Eskiden tümü düşürülüyordu; karşı taraf aynı segmenti
            // giderek seyrelen aralıklarla ~10 dk yeniden gönderip vazgeçiyordu.
            if (seq_lt(seq, c->rcv_nxt) && seq_lt(c->rcv_nxt, seq + (uint32_t)dlen)) {
                uint32_t skip = c->rcv_nxt - seq;
                data += skip;
                dlen -= skip;
                seq = c->rcv_nxt;
            }
            if (seq == c->rcv_nxt) {
                size_t room = RX_BUF_SIZE - c->rx_len, n = dlen < room ? dlen : room;
                for (size_t i = 0; i < n; i++) c->rx[(c->rx_head + c->rx_len + i) % RX_BUF_SIZE] = data[i];
                c->rx_len += n;
                c->rcv_nxt += (uint32_t)n;        // sığmayan kısım yeniden gönderilir
            }
            need_ack = true;                       // sırası bozuksa da mevcut konumu bildir
        }
        if ((h->flags & F_FIN) && seq + dlen == c->rcv_nxt && !c->peer_fin) {
            c->rcv_nxt++;
            c->peer_fin = true;
            need_ack = true;
        }
        if (need_ack) send_segment(c, F_ACK, c->snd_nxt, NULL, 0);
    }
    rmutex_unlock(&tcp_mutex);
}

static void release(struct tcp_conn *c) {
    rmutex_lock(&tcp_mutex);
    kfree(c->rx);
    c->rx = NULL;
    c->state = ST_FREE;
    rmutex_unlock(&tcp_mutex);
}

struct tcp_conn *tcp_connect(ip4_t dst, uint16_t port, uint64_t timeout_ms) {
    if (!net_cfg.configured) return NULL;
    rmutex_lock(&tcp_mutex);
    struct tcp_conn *c = NULL;
    for (int i = 0; i < TCP_MAX_CONNS && !c; i++) if (conns[i].state == ST_FREE) c = &conns[i];
    uint8_t *buf = c ? kmalloc(RX_BUF_SIZE) : NULL;
    if (!c || !buf) { rmutex_unlock(&tcp_mutex); kfree(buf); return NULL; }
    uint32_t iss = (uint32_t)(timer_ticks() * 2654435761u) ^ 0x5A5A1234u;
    *c = (struct tcp_conn){
        .state = ST_SYN_SENT, .rip = dst, .lport = next_port++, .rport = port,
        .snd_una = iss, .snd_nxt = iss + 1, .rx = buf,
    };
    if (next_port > 60000) next_port = 40000;
    rmutex_unlock(&tcp_mutex);

    uint64_t end = timer_ticks() + timeout_ms * TIMER_HZ / 1000, next_send = 0;
    while (c->state == ST_SYN_SENT && timer_ticks() < end) {
        if (timer_ticks() >= next_send) {          // SYN'i 1 sn'de bir tekrarla
            send_segment(c, F_SYN, iss, NULL, 0);
            next_send = timer_ticks() + TIMER_HZ;
        }
        task_sleep_ms(2);
    }
    if (c->state != ST_ESTABLISHED) { release(c); return NULL; }
    return c;
}

bool tcp_send(struct tcp_conn *c, const void *data, size_t len) {
    const uint8_t *p = data;
    while (len > 0) {
        if (c->state != ST_ESTABLISHED) return false;
        size_t n = len < MSS ? len : MSS;
        rmutex_lock(&tcp_mutex);
        uint32_t seq = c->snd_nxt;
        c->snd_nxt += (uint32_t)n;
        rmutex_unlock(&tcp_mutex);
        // Onay gelene kadar 500 ms'de bir yeniden gönder (en fazla 8 deneme)
        bool acked = false;
        for (int tries = 0; tries < 8 && !acked && !c->reset; tries++) {
            rmutex_lock(&tcp_mutex);
            send_segment(c, F_ACK | F_PSH, seq, p, n);
            rmutex_unlock(&tcp_mutex);
            for (uint64_t end = timer_ticks() + TIMER_HZ / 2; timer_ticks() < end; task_sleep_ms(1))
                if (seq_le(seq + (uint32_t)n, c->snd_una)) { acked = true; break; }
        }
        if (!acked) return false;
        p += n;
        len -= n;
    }
    return true;
}

int64_t tcp_recv(struct tcp_conn *c, void *buf, size_t max, uint64_t timeout_ms) {
    uint64_t end = timer_ticks() + timeout_ms * TIMER_HZ / 1000;
    while (c->rx_len == 0) {
        if (c->reset) return -1;
        if (c->peer_fin) return 0;
        if (timer_ticks() >= end) return -2;
        task_sleep_ms(1);
    }
    rmutex_lock(&tcp_mutex);
    bool was_small = rx_window(c) < 8192;
    size_t n = c->rx_len < max ? c->rx_len : max;
    for (size_t i = 0; i < n; i++) ((uint8_t *)buf)[i] = c->rx[(c->rx_head + i) % RX_BUF_SIZE];
    c->rx_head = (c->rx_head + n) % RX_BUF_SIZE;
    c->rx_len -= n;
    if (was_small && c->state == ST_ESTABLISHED) send_segment(c, F_ACK, c->snd_nxt, NULL, 0);  // pencere açıldı
    rmutex_unlock(&tcp_mutex);
    return (int64_t)n;
}

void tcp_close(struct tcp_conn *c) {
    if (!c) return;
    if (c->state == ST_ESTABLISHED && !c->reset) {
        rmutex_lock(&tcp_mutex);
        uint32_t seq = c->snd_nxt++;
        send_segment(c, F_FIN | F_ACK, seq, NULL, 0);
        rmutex_unlock(&tcp_mutex);
        for (uint64_t end = timer_ticks() + TIMER_HZ; timer_ticks() < end && seq_lt(c->snd_una, c->snd_nxt); )
            task_sleep_ms(2);
    }
    release(c);
}
