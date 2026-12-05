// ortam: ortam değişkenlerini gösterir (kabukta export ile verilenler programlara geçer).
//   ortam          hepsi (AD=değer)
//   ortam AD       sadece değeri; yoksa çıkış kodu 1
#include "anka.h"

int main(int argc, char **argv) {
    if (argc > 1) {
        int missing = 0;
        for (int i = 1; i < argc; i++) {
            const char *v = getenv(argv[i]);
            if (v) printf("%s\n", v);
            else missing = 1;
        }
        return missing;
    }
    static char buf[8192];
    long n = env_list(buf, sizeof buf);
    if (n > (long)sizeof buf) n = sizeof buf;
    for (long i = 0; i < n; ) {
        printf("%s\n", buf + i);
        i += (long)strlen(buf + i) + 1;
    }
    return 0;
}
