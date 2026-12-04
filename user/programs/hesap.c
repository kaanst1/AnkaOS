// Hesap: hesap makinesi. Fare ya da klavye: rakamlar, + - * /, Enter veya = sonuç, ',' veya '.' ondalık,
// Backspace sil, C / Esc temizle (boşken Esc çıkar), % yüzde.
// Programlarda kayan nokta (FPU) yok: sayılar 6 ondalık basamaklı sabit nokta (x 1 000 000) tutulur.
#include "anka.h"

#define W 264
#define H 352
#define DISP_H 84
#define S 1000000LL                 // ölçek: 6 ondalık

#define C_BG    0x1B1D2A
#define C_DISP  0x14151F
#define C_TEXT  0xE0DED4
#define C_DIM   0x8D8B85
#define C_KEY   0x2B2D42
#define C_OP    0x3A3D5C
#define C_EQ    0xF48C06
#define C_ERR   0xEF476F

static const char *keys[5][4] = {
    { "C", "<", "%", "/" },
    { "7", "8", "9", "x" },
    { "4", "5", "6", "-" },
    { "1", "2", "3", "+" },
    { "+/-", "0", ",", "=" },
};

static struct canvas cv;
static int win;
static int64_t acc;                 // önceki değer
static char op;                     // bekleyen işlem (0: yok)
static char entry[24] = "0";        // yazılmakta olan sayı
static bool fresh = true;           // sıradaki rakam yeni sayı başlatır
static char expr[48];               // üstteki küçük satır
static bool error;
static int pressed_r = -1, pressed_c = -1;

// "12,5" -> 12500000
static bool parse(const char *s, int64_t *out) {
    bool neg = *s == '-';
    if (neg) s++;
    int64_t ip = 0, fp = 0, scale = S / 10;
    for (; *s && *s != ','; s++) {
        if (__builtin_mul_overflow(ip, 10, &ip) || __builtin_add_overflow(ip, *s - '0', &ip)) return false;
    }
    if (*s == ',') for (s++; *s && scale; s++, scale /= 10) fp += (*s - '0') * scale;
    int64_t v;
    if (__builtin_mul_overflow(ip, S, &v) || __builtin_add_overflow(v, fp, &v)) return false;
    *out = neg ? -v : v;
    return true;
}

// 12500000 -> "12,5"
static void format(int64_t v, char *out, size_t n) {
    bool neg = v < 0;
    uint64_t u = neg ? (uint64_t)(-(v + 1)) + 1 : (uint64_t)v;
    uint64_t ip = u / S, fp = u % S;
    char frac[8];
    snprintf(frac, sizeof frac, "%06lu", (unsigned long)fp);
    int k = 5;
    while (k >= 0 && frac[k] == '0') frac[k--] = 0;
    // Binlik ayırıcı (nokta)
    char digits[24], grouped[32];
    snprintf(digits, sizeof digits, "%lu", (unsigned long)ip);
    int len = (int)strlen(digits), g = 0;
    for (int i = 0; i < len; i++) {
        if (i && (len - i) % 3 == 0) grouped[g++] = '.';
        grouped[g++] = digits[i];
    }
    grouped[g] = 0;
    snprintf(out, n, "%s%s%s%s", neg ? "-" : "", grouped, frac[0] ? "," : "", frac);
}

static void set_error(const char *why) {
    error = true;
    snprintf(entry, sizeof entry, "%s", why);
    op = 0;
    fresh = true;
}

static bool apply(int64_t a, char o, int64_t b, int64_t *r) {
    switch (o) {
    case '+': return !__builtin_add_overflow(a, b, r);
    case '-': return !__builtin_sub_overflow(a, b, r);
    case 'x': {                     // a*b/S: a'yı tam + kesir diye bölerek taşmayı geciktir
        int64_t ah = a / S, al = a % S, t1, t2;
        if (__builtin_mul_overflow(ah, b, &t1) || __builtin_mul_overflow(al, b / S, &t2)) return false;
        int64_t t3 = al * (b % S) / S;
        return !__builtin_add_overflow(t1, t2, r) && !__builtin_add_overflow(*r, t3, r);
    }
    case '/': {                     // a*S/b, uzun bölme gibi: tam kısım + kalanın kesri
        if (b == 0) return false;
        int64_t q = a / b, rem = a % b, qs, fr = 0;
        if (__builtin_mul_overflow(q, S, &qs)) return false;
        for (int64_t m = S / 10; m; m /= 10) {   // her ondalık basamak için kalan x 10
            if (__builtin_mul_overflow(rem, 10, &rem)) return false;
            fr += rem / b * m;
            rem %= b;
        }
        return !__builtin_add_overflow(qs, fr, r);
    }
    }
    *r = b;
    return true;
}

static void digit(char d) {
    if (error) { error = false; snprintf(entry, sizeof entry, "0"); }
    if (fresh) { snprintf(entry, sizeof entry, "%s", d == ',' ? "0," : (char[]){ d, 0 }); fresh = false; return; }
    size_t n = strlen(entry);
    if (n >= 15) return;
    if (d == ',' && strchr(entry, ',')) return;
    if (!strcmp(entry, "0") && d != ',') { entry[0] = d; return; }
    if (!strcmp(entry, "-0") && d != ',') { entry[1] = d; return; }
    entry[n] = d;
    entry[n + 1] = 0;
}

static int64_t entry_value(void) {
    int64_t v = 0;
    if (!error) parse(entry, &v);
    return v;
}

static void show(int64_t v) {
    char t[32];
    format(v, t, sizeof t);
    snprintf(entry, sizeof entry, "%s", t);
    // Gösterimdeki binlik noktalarını kaldırarak tekrar ayrıştırılabilir tut
    int k = 0;
    for (int i = 0; entry[i]; i++) if (entry[i] != '.') entry[k++] = entry[i];
    entry[k] = 0;
}

static void operator_key(char o) {
    if (error) return;
    int64_t v = entry_value();
    if (op && !fresh) {
        int64_t r;
        if (!apply(acc, op, v, &r)) { set_error(op == '/' && v == 0 ? "Sıfıra bölünmez" : "Taşma"); return; }
        acc = r;
    } else if (!op || !fresh) {
        acc = v;
    }
    op = o;
    fresh = true;
    char a[32];
    format(acc, a, sizeof a);
    snprintf(expr, sizeof expr, "%s %s", a, (char[]){ o, 0 });
    show(acc);
}

static void equals(void) {
    if (error || !op) return;
    int64_t v = entry_value(), r;
    char a[32], b[32];
    format(acc, a, sizeof a);
    format(v, b, sizeof b);
    if (!apply(acc, op, v, &r)) { set_error(op == '/' && v == 0 ? "Sıfıra bölünmez" : "Taşma"); expr[0] = 0; return; }
    snprintf(expr, sizeof expr, "%s %s %s =", a, (char[]){ op, 0 }, b);
    show(r);
    acc = r;
    op = 0;
    fresh = true;
}

static void clear(void) {
    acc = 0; op = 0; fresh = true; error = false;
    snprintf(entry, sizeof entry, "0");
    expr[0] = 0;
}

static bool press(const char *k) {
    if (!strcmp(k, "C")) clear();
    else if (!strcmp(k, "<")) {
        if (error || fresh) return true;
        size_t n = strlen(entry);
        if (n <= 1 || (n == 2 && entry[0] == '-')) snprintf(entry, sizeof entry, "0");
        else entry[n - 1] = 0;
    } else if (!strcmp(k, "%")) {                   // yüzde: işlemde acc'nin yüzdesi, yoksa /100
        int64_t v = entry_value(), r;
        if (op == '+' || op == '-') { if (apply(acc, 'x', v / 100, &r)) show(r); }
        else show(v / 100);
        fresh = true;
    } else if (!strcmp(k, "+/-")) {
        if (error) return true;
        if (entry[0] == '-') memmove(entry, entry + 1, strlen(entry));
        else if (strcmp(entry, "0")) { memmove(entry + 1, entry, strlen(entry) + 1); entry[0] = '-'; }
    } else if (!strcmp(k, "=")) equals();
    else if (k[0] >= '0' && k[0] <= '9') digit(k[0]);
    else if (k[0] == ',') digit(',');
    else operator_key(k[0]);
    return true;
}

static void key_rect(int r, int c, int *x, int *y, int *w, int *h) {
    int gap = 6, kw = (W - gap * 5) / 4, kh = (H - DISP_H - gap * 6) / 5;
    *x = gap + c * (kw + gap);
    *y = DISP_H + gap + r * (kh + gap);
    *w = kw;
    *h = kh;
}

static void draw(void) {
    cv_fill(&cv, 0, 0, W, H, C_BG);
    cv_fill(&cv, 0, 0, W, DISP_H, C_DISP);
    cv_text(&cv, W - 12 - cv_text_width(expr, 1), 12, expr, C_DIM, 1);
    // Ana sayı: sığarsa 2x, sığmazsa 1x
    char shown[40];
    int64_t v;
    if (!error && parse(entry, &v) && !strchr(entry, ',')) format(v, shown, sizeof shown);
    else if (!error && strchr(entry, ',')) {                 // yazılırken ondalık kısmı olduğu gibi göster
        char ip[24];
        int i = 0;
        while (entry[i] && entry[i] != ',') { ip[i] = entry[i]; i++; }
        ip[i] = 0;
        int64_t iv = 0;
        parse(ip, &iv);
        char g[32];
        format(iv, g, sizeof g);
        snprintf(shown, sizeof shown, "%s%s%s", (entry[0] == '-' && iv == 0) ? "-" : "", g, entry + i);
    } else snprintf(shown, sizeof shown, "%s", entry);
    int scale = cv_text_width(shown, 2) <= W - 24 ? 2 : 1;
    cv_text(&cv, W - 12 - cv_text_width(shown, scale), scale == 2 ? 40 : 52, shown, error ? C_ERR : C_TEXT, scale);
    for (int r = 0; r < 5; r++)
        for (int c = 0; c < 4; c++) {
            int x, y, w, h;
            key_rect(r, c, &x, &y, &w, &h);
            const char *k = keys[r][c];
            bool isop = c == 3 || r == 0;
            uint32_t col = !strcmp(k, "=") ? C_EQ : isop ? C_OP : C_KEY;
            if (r == pressed_r && c == pressed_c) col = 0x4CC9F0;
            cv_fill(&cv, x, y, w, h, col);
            const char *label = !strcmp(k, "<") ? "Sil" : k;      // (fontta × ÷ yok)
            cv_text(&cv, x + (w - cv_text_width(label, 1)) / 2, y + (h - 16) / 2, label, C_TEXT, 1);
        }
    win_draw(win, cv.px, W, H);
}

int main(void) {
    win = win_create(W, H, "Hesap");
    if (win < 0 || !cv_init(&cv, W, H)) { printf("Pencere açılamadı\n"); return 1; }
    clear();
    bool redraw = true;
    for (;;) {
        if (redraw) { draw(); redraw = false; }
        struct win_event ev;
        if (!win_event(win, &ev, 1000)) continue;
        redraw = true;
        if (ev.type == EV_CLOSE) return 0;
        if (ev.type == EV_DOWN) {
            for (int r = 0; r < 5; r++)
                for (int c = 0; c < 4; c++) {
                    int x, y, w, h;
                    key_rect(r, c, &x, &y, &w, &h);
                    if (ev.a >= x && ev.a < x + w && ev.b >= y && ev.b < y + h) {
                        pressed_r = r; pressed_c = c;
                        press(keys[r][c]);
                    }
                }
        } else if (ev.type == EV_UP) {
            pressed_r = pressed_c = -1;
        } else if (ev.type == EV_KEY) {
            uint32_t k = (uint32_t)ev.a;
            if (k == 27) { if (!strcmp(entry, "0") && !op) return 0; clear(); }
            else if (k >= '0' && k <= '9') digit((char)k);
            else if (k == ',' || k == '.') digit(',');
            else if (k == '+' || k == '-' || k == '/') operator_key((char)k);
            else if (k == '*' || k == 'x' || k == 'X') operator_key('x');
            else if (k == '\n' || k == '=') equals();
            else if (k == '\b') press("<");
            else if (k == 'c' || k == 'C' || k == TUS_SIL) clear();
            else if (k == '%') press("%");
            else redraw = false;
        } else redraw = false;
    }
}
