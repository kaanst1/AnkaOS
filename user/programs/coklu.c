// Bir programın birden fazla kopyasını aynı anda başlatır, hepsini bekler ve toplam süreyi yazar.
//   coklu 4 yuk 20000000     -> dört yuk aynı anda (çok çekirdekte paralel çalışır)
#include "anka.h"

#define MAX_KOPYA 64

int main(int argc, char **argv) {
    if (argc < 3) {
        eprintf("Kullanım: coklu <kopya sayısı> <program> [argümanlar...]\n");
        return 1;
    }
    int n = atoi(argv[1]);
    if (n < 1 || n > MAX_KOPYA) { eprintf("coklu: kopya sayısı 1-%d olmalı\n", MAX_KOPYA); return 1; }
    char path[64];
    if (argv[2][0] == '/') snprintf(path, sizeof path, "%s", argv[2]);
    else {
        struct anka_stat st;
        snprintf(path, sizeof path, "/bin/%s", argv[2]);
        if (stat(path, &st) != 0) snprintf(path, sizeof path, "/programlar/%s", argv[2]);   // kur ile kurulan
    }

    long pids[MAX_KOPYA];
    uint64_t start = uptime_ms();
    int started = 0;
    for (int i = 0; i < n; i++) {
        pids[i] = spawn(path, argv + 2, argc - 2);
        if (pids[i] < 0) { eprintf("coklu: %s başlatılamadı\n", path); break; }
        started++;
    }
    int failed = 0;
    for (int i = 0; i < started; i++) {
        long code = wait_pid(pids[i], true);
        if (code != 0) failed++;
    }
    set_color(RENK_SOLUK);
    eprintf("coklu: %d kopya, toplam %lu ms%s\n", started, uptime_ms() - start, failed ? " (bazıları hata verdi)" : "");
    set_color(RENK_NORMAL);
    return failed ? 2 : 0;
}
