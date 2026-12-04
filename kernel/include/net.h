#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// ---- bayt sırası (ağ = big-endian) ----
static inline uint16_t htons(uint16_t v) { return (uint16_t)((v << 8) | (v >> 8)); }
static inline uint16_t ntohs(uint16_t v) { return htons(v); }
static inline uint32_t htonl(uint32_t v) {
    return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24);
}
static inline uint32_t ntohl(uint32_t v) { return htonl(v); }

// IPv4 adresleri ağ bayt sırasında tutulur (ip[0] ilk oktet)
typedef uint32_t ip4_t;
#define IP4(a, b, c, d) ((ip4_t)((a) | (b) << 8 | (c) << 16 | (uint32_t)(d) << 24))

struct net_config {
    bool up;                // kart var ve bağlantı kuruldu
    bool configured;        // DHCP'den IP alındı
    uint8_t mac[6];
    ip4_t ip, mask, gateway, dns;
    uint64_t rx_packets, tx_packets, rx_bytes, tx_bytes, rx_dropped;
    char nic_name[32];
};
extern struct net_config net_cfg;

// ---- sürücüler ----
// Her ağ kartı sürücüsü init'te net_cfg.mac / nic_name / up'ı doldurur ve bu işlemleri verir.
typedef void (*frame_handler_t)(const uint8_t *frame, size_t len);
struct nic_ops {
    bool (*send)(const void *frame, size_t len);
    int (*poll)(frame_handler_t handler);      // gelen çerçeveleri handler'a verir, sayısını döner
    bool (*link_up)(void);
};
bool e1000_init(struct nic_ops *ops);         // Intel e1000/e1000e
bool rtl8139_init(struct nic_ops *ops);       // Realtek RTL8139 (eski, QEMU'da var)
bool rtl8169_init(struct nic_ops *ops);       // Realtek RTL8111/8168/8169 (bugünkü masaüstüler)

// ---- yığın ----
bool net_init(void);                         // kartı başlat, net görevini kur, DHCP
void net_format_ip(ip4_t ip, char *buf);     // "10.0.2.15"
bool net_parse_ip(const char *s, ip4_t *out);
uint16_t net_checksum(const void *data, size_t len, uint32_t initial);

// Ethernet + ARP + IPv4
#define ETH_TYPE_IP  0x0800
#define ETH_TYPE_ARP 0x0806
#define IP_PROTO_ICMP 1
#define IP_PROTO_TCP  6
#define IP_PROTO_UDP  17
bool arp_resolve(ip4_t ip, uint8_t mac[6], uint64_t timeout_ms);
bool ip_send(ip4_t dst, uint8_t proto, const void *payload, size_t len);

// ICMP ping: yanıt süresi (ms), zaman aşımında -1
int64_t icmp_ping(ip4_t dst, uint16_t seq, uint64_t timeout_ms);

// UDP
typedef void (*udp_handler_t)(ip4_t src, uint16_t src_port, const uint8_t *data, size_t len, void *ctx);
bool udp_bind(uint16_t port, udp_handler_t handler, void *ctx);
void udp_unbind(uint16_t port);
bool udp_send(ip4_t dst, uint16_t src_port, uint16_t dst_port, const void *data, size_t len);
uint16_t udp_ephemeral_port(void);

// DHCP ve DNS
bool dhcp_configure(uint64_t timeout_ms);
bool dns_resolve(const char *name, ip4_t *out, uint64_t timeout_ms);
// "10.0.2.2" ya da "ornek.com" -> IP
bool net_lookup(const char *host, ip4_t *out);

// TCP (istemci)
struct tcp_conn;
struct tcp_conn *tcp_connect(ip4_t dst, uint16_t port, uint64_t timeout_ms);
bool tcp_send(struct tcp_conn *c, const void *data, size_t len);
// Okunan bayt; 0 = karşı taraf kapattı; -1 = hata/sıfırlama; -2 = zaman aşımı
int64_t tcp_recv(struct tcp_conn *c, void *buf, size_t max, uint64_t timeout_ms);
void tcp_close(struct tcp_conn *c);

// Gelen paketler (net.c içinde dağıtılır)
void tcp_input(ip4_t src, const uint8_t *seg, size_t len);
void udp_input(ip4_t src, const uint8_t *dgram, size_t len);
