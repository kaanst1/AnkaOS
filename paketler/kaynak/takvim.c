// takvim: aylık takvim (hafta pazartesi başlar), bugün ve resmi tatiller işaretli.
//   takvim            bu ay
//   takvim 5          bu yılın mayısı
//   takvim 5 2027     2027 mayısı
//   takvim 2027       2027'nin tüm ayları
#include "anka.h"

static const char *months[12] = { "Ocak", "Şubat", "Mart", "Nisan", "Mayıs", "Haziran", "Temmuz",
                                  "Ağustos", "Eylül", "Ekim", "Kasım", "Aralık" };
// Sabit tarihli resmi tatiller (dini bayramlar ay takvimine göre değiştiği için yok)
static const struct { int m, d; const char *name; } holidays[] = {
    { 1, 1, "Yılbaşı" }, { 4, 23, "Ulusal Egemenlik ve Çocuk Bayramı" }, { 5, 1, "Emek ve Dayanışma Günü" },
    { 5, 19, "Atatürk'ü Anma, Gençlik ve Spor Bayramı" }, { 7, 15, "Demokrasi ve Milli Birlik Günü" },
    { 8, 30, "Zafer Bayramı" }, { 10, 29, "Cumhuriyet Bayramı" },
};
#define NHOL (int)(sizeof holidays / sizeof holidays[0])

static bool leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
static int days_in(int m, int y) {
    static const int d[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return m == 2 && leap(y) ? 29 : d[m - 1];
}
// 0 = pazartesi (Sakamoto)
static int weekday(int y, int m, int d) {
    static const int t[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) y--;
    int w = (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;   // 0 = pazar
    return (w + 6) % 7;
}
static void spaces(int n) { while (n-- > 0) write(" ", 1); }

static const char *holiday(int m, int d) {
    for (int i = 0; i < NHOL; i++) if (holidays[i].m == m && holidays[i].d == d) return holidays[i].name;
    return NULL;
}

static void month(int m, int y, const struct anka_time *today, bool list_holidays) {
    char title[32];
    snprintf(title, sizeof title, "%s %d", months[m - 1], y);
    int pad = (20 - (int)utf8_len(title)) / 2;
    spaces(pad);
    set_color(RENK_TURUNCU); printf("%s\n", title); set_color(RENK_NORMAL);
    set_color(RENK_SOLUK); printf("Pt Sa Ça Pe Cu "); set_color(RENK_KIRMIZI); printf("Ct Pz\n"); set_color(RENK_NORMAL);
    int first = weekday(y, m, 1), n = days_in(m, y);
    spaces(first * 3);
    for (int d = 1; d <= n; d++) {
        int wd = (first + d - 1) % 7;
        bool is_today = today && today->year == y && today->month == m && today->day == d;
        if (is_today) set_color(RENK_TURUNCU);
        else if (holiday(m, d) || wd >= 5) set_color(RENK_KIRMIZI);
        printf("%2d", d);
        set_color(RENK_NORMAL);
        printf(wd == 6 || d == n ? "\n" : " ");
    }
    if (list_holidays)
        for (int d = 1; d <= n; d++) {
            const char *h = holiday(m, d);
            if (h) { set_color(RENK_KIRMIZI); printf("%2d", d); set_color(RENK_SOLUK); printf(" %s\n", h); set_color(RENK_NORMAL); }
        }
}

int main(int argc, char **argv) {
    struct anka_time now;
    get_time(&now);
    int m = now.month, y = now.year;
    if (argc == 2 && atoi(argv[1]) > 12) {
        y = atoi(argv[1]);
        for (int i = 1; i <= 12; i++) { month(i, y, &now, false); printf("\n"); }
        return 0;
    }
    if (argc >= 2) m = atoi(argv[1]);
    if (argc >= 3) y = atoi(argv[2]);
    if (m < 1 || m > 12 || y < 1 || y > 9999) { eprintf("Kullanım: takvim [ay [yıl]] | takvim yıl\n"); return 1; }
    month(m, y, &now, true);
    return 0;
}
