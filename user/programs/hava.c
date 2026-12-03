// hava: wttr.in'den hava durumu (HTTP, kullanıcı modunda). Kullanım: hava [şehir]
#include "anka.h"

int main(int argc, char **argv) {
    const char *city = argc > 1 ? argv[1] : "Istanbul";
    uint32_t ip;
    if (net_lookup("wttr.in", &ip) != 0) { printf("hava: wttr.in çözülemedi (ağ var mı?)\n"); return 1; }
    int s = tcp_connect(ip, 80, 8000);
    if (s < 0) { printf("hava: wttr.in'e bağlanılamadı\n"); return 1; }
    char req[512];
    // %l konum, %C durum, %t sıcaklık, %f hissedilen, %h nem (emoji içermeyen biçim)
    int rl = snprintf(req, sizeof req,
        "GET /%s?format=%%l:+%%C,+%%t+(hissedilen+%%f),+nem+%%h&lang=tr HTTP/1.0\r\n"
        "Host: wttr.in\r\nUser-Agent: curl/8 (AnkaOS)\r\nConnection: close\r\n\r\n", city);
    tcp_send(s, req, (size_t)rl);
    char resp[4096];
    size_t len = 0;
    long n;
    while (len < sizeof resp - 1 && (n = tcp_recv(s, resp + len, sizeof resp - 1 - len, 10000)) > 0) len += (size_t)n;
    close(s);
    resp[len] = '\0';
    char *body = NULL;
    for (size_t i = 0; i + 3 < len; i++)
        if (resp[i] == '\r' && resp[i + 1] == '\n' && resp[i + 2] == '\r' && resp[i + 3] == '\n') { body = resp + i + 4; break; }
    if (!body || atoi(resp + 9) != 200) {
        char *eol = strchr(resp, '\r');
        if (eol) *eol = '\0';
        printf("hava: servis cevap vermedi (%s)\n", len ? resp : "bağlantı kapandı");
        return 1;
    }
    // "°" fontta yok: "°C" -> " derece"
    char out[2048];
    size_t o = 0;
    for (char *p = body; *p && o < sizeof out - 8; p++) {
        if ((unsigned char)p[0] == 0xC2 && (unsigned char)p[1] == 0xB0) {
            memcpy(out + o, " derece", 7); o += 7; p++;
            if (p[1] == 'C') p++;
        } else out[o++] = *p;
    }
    out[o] = '\0';
    set_color(RENK_MAVI);
    printf("%s", out);
    set_color(RENK_NORMAL);
    if (o && out[o - 1] != '\n') printf("\n");
    return 0;
}
