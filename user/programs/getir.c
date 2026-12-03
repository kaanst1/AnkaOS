// getir: HTTP ile dosya/sayfa indirir (kullanıcı modunda, soket sistem çağrılarıyla).
//   getir http://adres[:port]/yol [dosya]
// Dosya verilmezse gövde stdout'a yazılır (borulara verilebilir: getir ... | bul kelime)
#include "anka.h"

int main(int argc, char **argv) {
    if (argc < 2) { printf("Kullanım: getir http://adres[:port]/yol [dosya]\n"); return 1; }
    const char *u = argv[1];
    if (!strncmp(u, "https://", 8)) { printf("getir: https desteklenmiyor (TLS yok)\n"); return 1; }
    if (!strncmp(u, "http://", 7)) u += 7;
    char host[128];
    size_t hl = 0;
    while (*u && *u != '/' && *u != ':' && hl < sizeof host - 1) host[hl++] = *u++;
    host[hl] = '\0';
    int port = 80;
    if (*u == ':') { port = atoi(u + 1); while (*u && *u != '/') u++; }
    const char *path = *u ? u : "/";

    uint32_t ip;
    if (net_lookup(host, &ip) != 0) { printf("getir: %s çözülemedi (ağ var mı?)\n", host); return 1; }
    int s = tcp_connect(ip, (uint16_t)port, 5000);
    if (s < 0) { printf("getir: %s:%d bağlanılamadı\n", host, port); return 1; }
    char req[512];
    int rl = snprintf(req, sizeof req, "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: curl/8 (AnkaOS getir)\r\n"
                      "Connection: close\r\n\r\n", path, host);
    if (tcp_send(s, req, (size_t)rl) < 0) { printf("getir: istek gönderilemedi\n"); return 1; }

    size_t cap = 65536, len = 0;
    char *resp = malloc(cap);
    long n;
    uint64_t start = uptime_ms();
    while ((n = tcp_recv(s, resp + len, cap - len - 1, 10000)) > 0) {
        len += (size_t)n;
        if (cap - len < 4096) { cap *= 2; resp = realloc(resp, cap); }
    }
    close(s);
    resp[len] = '\0';
    char *body = NULL;
    for (size_t i = 0; i + 3 < len; i++)
        if (resp[i] == '\r' && resp[i + 1] == '\n' && resp[i + 2] == '\r' && resp[i + 3] == '\n') { body = resp + i + 4; break; }
    if (!body) { printf("getir: geçersiz cevap\n"); return 1; }
    size_t blen = len - (size_t)(body - resp);
    char *eol = strchr(resp, '\r');
    if (eol) *eol = '\0';
    int status = atoi(resp + 9);

    if (argc >= 3) {
        if (file_write(argv[2], body, blen, false) < 0) { printf("getir: %s yazılamadı\n", argv[2]); return 1; }
        set_color(RENK_SOLUK);
        printf("%s: %lu bayt, %lu ms -> %s\n", resp, blen, uptime_ms() - start, argv[2]);
        set_color(RENK_NORMAL);
    } else {
        write(body, blen);
        if (blen && body[blen - 1] != '\n') write("\n", 1);
    }
    return status == 200 ? 0 : 2;
}
