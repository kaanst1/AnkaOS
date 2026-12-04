// yaz: stdin'i dosyaya yazar. Kabuk "komut > dosya" yönlendirmesini bununla yapar.
//   yaz dosya      (üzerine yaz)      yaz dosya -a   (sonuna ekle)
#include "anka.h"

int main(int argc, char **argv) {
    if (argc < 2) { eprintf("Kullanım: komut | yaz dosya [-a]\n"); return 1; }
    bool append = argc > 2 && !strcmp(argv[2], "-a");
    char buf[4096];
    long n;
    bool first = true;
    if (!append && file_write(argv[1], "", 0, false) < 0) {   // önce boşalt (boş çıktıda da dosya oluşsun)
        eprintf("yaz: %s yazılamadı\n", argv[1]);
        return 1;
    }
    while ((n = read_stdin(buf, sizeof buf)) > 0) {
        if (file_write(argv[1], buf, (size_t)n, true) < 0) { eprintf("yaz: %s yazılamadı\n", argv[1]); return 1; }
        first = false;
    }
    (void)first;
    return 0;
}
