// oku: dosyaları sırayla stdout'a yazar (program olan 'cat'; borunun ikinci aşamasında da kullanılabilir).
// Kabuk "komut < dosya" yönlendirmesini bununla yapar: oku dosya | komut
#include "anka.h"

static int oku(const char *path, bool remove) {
    struct anka_stat st;
    long r = stat(path, &st);
    if (r < 0) { eprintf("oku: %s: bulunamadı\n", path); return 1; }
    if (st.type == 1) { eprintf("oku: %s: bir dizin\n", path); return 1; }
    size_t size = (size_t)st.size;
    char *buf = malloc(size + 1);
    if (!buf) { eprintf("oku: %s: bellek yetmedi\n", path); return 1; }
    long n = file_read(path, buf, size);
    if (n < 0) { free(buf); eprintf("oku: %s: okunamadı\n", path); return 1; }
    if (remove) unlink(path, false);          // -s: geçici dosya (kabuğun <<, <<< girişi)
    // Parça parça yaz: okuyan erken çıkarsa (bas gibi) boru kırılır, devam etme
    for (long o = 0; o < n; ) {
        long k = n - o > 4096 ? 4096 : n - o;
        if (write(buf + o, (size_t)k) < 0) { free(buf); return 141; }
        o += k;
    }
    free(buf);
    return 0;
}

int main(int argc, char **argv) {
    bool remove = argc > 1 && !strcmp(argv[1], "-s");
    if (argc < 2 + remove) { eprintf("Kullanım: oku [-s] dosya...  (-s: okuduktan sonra sil)\n"); return 1; }
    int code = 0;
    for (int i = 1 + remove; i < argc; i++) {
        int c = oku(argv[i], remove);
        if (c == 141) return c;
        if (c) code = c;
    }
    return code;
}
