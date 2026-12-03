// Sistem bilgisi: sadece sistem çağrılarıyla öğrenilebilir (kernel belleğini doğrudan göremez).
#include "anka.h"

int main(void) {
    struct anka_sysinfo si;
    struct anka_time t;
    sysinfo(&si);
    get_time(&t);
    uint64_t s = si.uptime_ms / 1000;
    set_color(RENK_TURUNCU); printf("AnkaOS %s\n", si.version); set_color(RENK_NORMAL);
    printf("  tarih       %02u.%02u.%04u %02u:%02u:%02u\n", t.day, t.month, t.year, t.hour, t.minute, t.second);
    printf("  açık kalma  %lu sa %lu dk %lu sn\n", s / 3600, (s / 60) % 60, s % 60);
    printf("  bellek      %lu / %lu MiB kullanımda\n", si.mem_used >> 20, si.mem_total >> 20);
    printf("  görevler    %lu\n", si.tasks);
    printf("  bu program  #%ld, ring 3\n", getpid());
    return 0;
}
