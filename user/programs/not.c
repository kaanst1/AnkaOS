// Not defteri: dosya sistem çağrıları. Notlar /ev/notlar.txt'de kalıcı olarak saklanır.
//   not                  notları göster
//   not <metin...>       yeni not ekle
#include "anka.h"

#define FILE "/ev/notlar.txt"

int main(int argc, char **argv) {
    if (argc > 1) {
        struct anka_time t;
        get_time(&t);
        char line[512];
        int n = snprintf(line, sizeof line, "[%02u.%02u %02u:%02u]", t.day, t.month, t.hour, t.minute);
        for (int i = 1; i < argc && n < (int)sizeof line - 2; i++)
            n += snprintf(line + n, sizeof line - (size_t)n, " %s", argv[i]);
        line[n++] = '\n';
        if (file_write(FILE, line, (size_t)n, true) < 0) { printf("Not yazılamadı\n"); return 1; }
        set_color(RENK_YESIL); printf("Not eklendi.\n"); set_color(RENK_NORMAL);
        return 0;
    }
    static char buf[8192];
    long n = file_read(FILE, buf, sizeof buf - 1);
    if (n <= 0) { printf("Henüz not yok. Eklemek için: not <metin>\n"); return 0; }
    buf[n] = '\0';
    set_color(RENK_TURUNCU); printf("Notların:\n"); set_color(RENK_NORMAL);
    write(buf, (size_t)n);
    return 0;
}
