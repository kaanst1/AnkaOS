// buyuk: stdin'i büyük harfe çevirir; Türkçe kurallarıyla (i -> İ, ı -> I, ç -> Ç ...).
#include "anka.h"

int main(void) {
    char buf[1024], out[2048];
    long n;
    while ((n = read_stdin(buf, sizeof buf)) > 0) {
        size_t o = 0;
        for (long i = 0; i < n; i++) {
            unsigned char c = (unsigned char)buf[i];
            if (c == 'i') { out[o++] = (char)0xC4; out[o++] = (char)0xB0; }      // i -> İ
            else if (c >= 'a' && c <= 'z') out[o++] = (char)(c - 32);
            else if (c == 0xC4 && i + 1 < n && (unsigned char)buf[i + 1] == 0xB1) { out[o++] = 'I'; i++; }  // ı -> I
            else if (c == 0xC4 && i + 1 < n && (unsigned char)buf[i + 1] == 0x9F) { out[o++] = (char)0xC4; out[o++] = (char)0x9E; i++; } // ğ
            else if (c == 0xC5 && i + 1 < n && (unsigned char)buf[i + 1] == 0x9F) { out[o++] = (char)0xC5; out[o++] = (char)0x9E; i++; } // ş
            else if (c == 0xC3 && i + 1 < n) {                                   // ç ö ü
                unsigned char d = (unsigned char)buf[i + 1];
                out[o++] = (char)0xC3;
                out[o++] = (char)(d == 0xA7 || d == 0xB6 || d == 0xBC ? d - 0x20 : d);
                i++;
            }
            else out[o++] = (char)c;
        }
        write(out, o);
    }
    return 0;
}
