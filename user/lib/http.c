// HTTP/HTTPS GET (getir ve kur ortak kullanır) ve SHA-256 (BearSSL).
#include "anka.h"
#include "bearssl.h"

static char http_err[128];
const char *http_user_agent = "curl/8 (AnkaOS)";
bool (*net_progress)(long got);
const char *http_error(void) { return http_err; }

// "http(s)://adres[:port]/yol" -> parçalar
static bool parse_url(const char *u, bool *tls, char *host, size_t hmax, int *port, const char **path) {
    *tls = !strncmp(u, "https://", 8);
    if (*tls) u += 8;
    else if (!strncmp(u, "http://", 7)) u += 7;
    else return false;
    size_t hl = 0;
    while (*u && *u != '/' && *u != ':' && hl < hmax - 1) host[hl++] = *u++;
    host[hl] = '\0';
    if (!hl) return false;
    *port = *tls ? 443 : 80;
    if (*u == ':') { *port = atoi(u + 1); while (*u && *u != '/') u++; }
    *path = *u ? u : "/";
    return true;
}

int http_get(const char *url, struct http_response *out, bool verbose) {
    memset(out, 0, sizeof *out);
    http_err[0] = 0;
    bool tls;
    char host[128];
    int port;
    const char *path;
    if (!parse_url(url, &tls, host, sizeof host, &port, &path)) {
        snprintf(http_err, sizeof http_err, "adres http:// ya da https:// ile başlamalı");
        return -1;
    }
    uint32_t ip;
    if (net_lookup(host, &ip) != 0) { snprintf(http_err, sizeof http_err, "%s çözülemedi (ağ var mı?)", host); return -1; }
    int s = -1;
    uint64_t t0 = uptime_ms();
    if (tls) {
        if (tls_open(host, ip, (uint16_t)port) < 0) { snprintf(http_err, sizeof http_err, "TLS: %s", tls_error()); return -1; }
        if (verbose) {
            set_color(RENK_SOLUK);
            printf("TLS 1.2 bağlantısı kuruldu, sertifika doğrulandı (%lu ms)\n", uptime_ms() - t0);
            set_color(RENK_NORMAL);
        }
    } else {
        s = tcp_connect(ip, (uint16_t)port, 5000);
        if (s < 0) { snprintf(http_err, sizeof http_err, "%s:%d bağlanılamadı", host, port); return -1; }
    }
    char req[2048];
    int rl = snprintf(req, sizeof req, "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: %s\r\n"
                      "Accept: text/html,text/plain;q=0.9,*/*;q=0.5\r\nAccept-Language: tr,en;q=0.8\r\n"
                      "Connection: close\r\n\r\n", path, host, http_user_agent);
    if ((tls ? tls_write(req, (size_t)rl) : tcp_send(s, req, (size_t)rl)) < 0) {
        snprintf(http_err, sizeof http_err, "istek gönderilemedi");
        if (tls) tls_close(); else close(s);
        return -1;
    }
    size_t cap = 65536, len = 0;
    char *resp = malloc(cap);
    long n;
    uint32_t waited = 0;
    bool aborted = false;                                  // iptal ya da bellek yetmedi
    for (;;) {
        n = tls ? tls_read(resp + len, cap - len - 1) : tcp_recv(s, resp + len, cap - len - 1, net_progress ? 200 : 10000);
        if (n == -2 && net_progress && (waited += 200) < 10000) {
            if (!net_progress(-1)) { aborted = true; break; }
            continue;
        }
        if (n <= 0) break;
        waited = 0;
        len += (size_t)n;
        if (cap - len < 4096) {
            char *nr = realloc(resp, cap * 2);
            if (!nr) { aborted = true; break; }
            resp = nr;
            cap *= 2;
        }
        if (net_progress && !net_progress((long)len)) { aborted = true; break; }
    }
    if (aborted) {
        if (tls) tls_close(); else close(s);
        free(resp);
        snprintf(http_err, sizeof http_err, "indirme yarıda kaldı");
        return -1;
    }
    bool tls_failed = n < 0 && tls;
    if (tls_failed) snprintf(http_err, sizeof http_err, "TLS: %s", tls_error());
    if (tls) tls_close(); else close(s);
    resp[len] = '\0';
    char *body = NULL;
    for (size_t i = 0; i + 3 < len; i++)
        if (resp[i] == '\r' && resp[i + 1] == '\n' && resp[i + 2] == '\r' && resp[i + 3] == '\n') { body = resp + i + 4; break; }
    if (!body || strncmp(resp, "HTTP/", 5)) {
        if (!tls_failed) snprintf(http_err, sizeof http_err, "geçersiz cevap");
        free(resp);
        return -1;
    }
    out->raw = resp;
    out->body = body;
    out->len = len - (size_t)(body - resp);
    out->status = atoi(resp + 9);
    char *eol = strchr(resp, '\r');
    size_t sl = eol ? (size_t)(eol - resp) : 0;
    if (sl >= sizeof out->status_line) sl = sizeof out->status_line - 1;
    memcpy(out->status_line, resp, sl);
    out->status_line[sl] = 0;
    out->ms = uptime_ms() - t0;
    return tls_failed ? -1 : 0;
}

void http_free(struct http_response *r) {
    free(r->raw);
    r->raw = r->body = NULL;
}

void sha256(const void *data, size_t len, uint8_t out[32]) {
    br_sha256_context c;
    br_sha256_init(&c);
    br_sha256_update(&c, data, len);
    br_sha256_out(&c, out);
}

void sha256_hex(const void *data, size_t len, char out[65]) {
    uint8_t h[32];
    sha256(data, len, h);
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) { out[2 * i] = hx[h[i] >> 4]; out[2 * i + 1] = hx[h[i] & 15]; }
    out[64] = 0;
}
