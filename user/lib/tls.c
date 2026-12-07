// TLS istemcisi: BearSSL'i AnkaOS'un TCP sistem çağrılarına bağlar.
// Sertifikalar gerçekten doğrulanır: kök sertifikalar (ta.h) derlemede Mac'in /etc/ssl/cert.pem
// dosyasından üretilir; geçerlilik tarihi için RTC saati kullanılır.
#include "anka.h"
#include "bearssl.h"
#include "ta.h"          // build/user/ta.h: TAs[], TAs_NUM

static br_ssl_client_context sc;
static br_x509_minimal_context xc;
static unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];
static br_sslio_context ioc;
static int sock = -1;
static char err_text[96];

static int sock_read(void *ctx, unsigned char *buf, size_t len) {
    (void)ctx;
    // net_progress varsa 200 ms'lik dilimlerle bekle (arada pencere çizilir / iptal edilebilir)
    for (uint32_t waited = 0;;) {
        long r = tcp_recv(sock, buf, len, net_progress ? 200 : 20000);
        if (r == -2 && net_progress && (waited += 200) < 20000) {
            if (!net_progress(-1)) return -1;
            continue;
        }
        return r > 0 ? (int)r : -1;
    }
}

static int sock_write(void *ctx, const unsigned char *buf, size_t len) {
    (void)ctx;
    return tcp_send(sock, buf, len) < 0 ? -1 : (int)len;
}

static void set_error(int code) {
    const char *m;
    switch (code) {
    case BR_ERR_X509_NOT_TRUSTED:     m = "sertifika güvenilir bir köke bağlanmıyor"; break;
    case BR_ERR_X509_EXPIRED:         m = "sertifikanın süresi dolmuş ya da saat yanlış"; break;
    case BR_ERR_X509_BAD_SERVER_NAME: m = "sertifika bu alan adına ait değil"; break;
    case BR_ERR_BAD_VERSION:          m = "sunucu TLS 1.2 desteklemiyor"; break;
    case BR_ERR_NO_RANDOM:            m = "rastgelelik kaynağı yok"; break;
    case BR_ERR_IO:                   m = "bağlantı koptu"; break;
    default:                          m = "TLS hatası"; break;
    }
    snprintf(err_text, sizeof err_text, "%s (BearSSL kodu %d)", m, code);
}

const char *tls_error(void) { return err_text; }

// 0000-01-01'den beri gün (BearSSL'in beklediği biçim)
static uint32_t days_since_year0(unsigned y, unsigned m, unsigned d) {
    int64_t yy = (int64_t)y - (m <= 2);
    int64_t era = (yy >= 0 ? yy : yy - 399) / 400;
    unsigned yoe = (unsigned)(yy - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (uint32_t)(era * 146097 + (int64_t)doe - 719468 + 719528);
}

int tls_open(const char *host, uint32_t ip, uint16_t port) {
    err_text[0] = '\0';
    sock = tcp_connect(ip, port, 8000);
    if (sock < 0) { snprintf(err_text, sizeof err_text, "bağlanılamadı"); return -1; }

    br_ssl_client_init_full(&sc, &xc, TAs, TAs_NUM);
    br_ssl_engine_set_buffer(&sc.eng, iobuf, sizeof iobuf, 1);
    unsigned char seed[48];
    get_random(seed, sizeof seed);
    br_ssl_engine_inject_entropy(&sc.eng, seed, sizeof seed);
    struct anka_time t;
    get_time(&t);
    br_x509_minimal_set_time(&xc, days_since_year0(t.year, t.month, t.day),
                             (uint32_t)(t.hour * 3600 + t.minute * 60 + t.second));
    if (!br_ssl_client_reset(&sc, host, 0)) { set_error(br_ssl_engine_last_error(&sc.eng)); close(sock); return -1; }
    br_sslio_init(&ioc, &sc.eng, sock_read, NULL, sock_write, NULL);

    // El sıkışmayı şimdi yap (hata varsa burada görünsün)
    br_sslio_flush(&ioc);
    if (br_ssl_engine_current_state(&sc.eng) == BR_SSL_CLOSED) {
        set_error(br_ssl_engine_last_error(&sc.eng));
        close(sock);
        sock = -1;
        return -1;
    }
    return 0;
}

long tls_write(const void *data, size_t len) {
    if (br_sslio_write_all(&ioc, data, len) < 0 || br_sslio_flush(&ioc) < 0) {
        set_error(br_ssl_engine_last_error(&sc.eng));
        return -1;
    }
    return (long)len;
}

long tls_read(void *buf, size_t max) {
    int r = br_sslio_read(&ioc, buf, max);
    if (r > 0) return r;
    int e = br_ssl_engine_last_error(&sc.eng);
    if (e == BR_ERR_OK) return 0;                 // düzgün kapanış
    // Birçok sunucu close_notify göndermeden kapatır: veri aldıktan sonra bu normal kabul edilir
    if (e == BR_ERR_IO) return 0;
    set_error(e);
    return -1;
}

void tls_close(void) {
    if (sock < 0) return;
    br_sslio_close(&ioc);
    close(sock);
    sock = -1;
}
