// getir: HTTP/HTTPS ile dosya/sayfa indirir (kullanıcı modunda, soket sistem çağrılarıyla;
// https için BearSSL ile TLS 1.2, sertifika doğrulamalı). İstemci kodu: user/lib/http.c
//   getir http(s)://adres[:port]/yol [dosya]
// Dosya verilmezse gövde stdout'a yazılır (borulara verilebilir: getir ... | bul kelime)
#include "anka.h"

int main(int argc, char **argv) {
    if (argc < 2) { eprintf("Kullanım: getir http(s)://adres[:port]/yol [dosya]\n"); return 1; }
    struct http_response r;
    int e = http_get(argv[1], &r, argc >= 3);
    if (e < 0) eprintf("getir: %s\n", http_error());
    if (!r.raw) return 1;                       // hiç cevap yok (kısmi TLS cevabı yine yazılır)
    if (argc >= 3) {
        if (file_write(argv[2], r.body, r.len, false) < 0) { eprintf("getir: %s yazılamadı\n", argv[2]); return 1; }
        set_color(RENK_SOLUK);
        printf("%s: %lu bayt, %lu ms -> %s\n", r.status_line, r.len, r.ms, argv[2]);
        set_color(RENK_NORMAL);
    } else {
        write(r.body, r.len);
        // Ekranda istem yeni satırda başlasın; yönlendirilmişse veri olduğu gibi kalsın (ikili dosyalar)
        if (r.len && r.body[r.len - 1] != '\n' && stdout_is_tty()) write("\n", 1);
    }
    return r.status == 200 ? 0 : 2;
}
