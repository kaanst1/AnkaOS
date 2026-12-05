// 2048: pencerede sayı kaydırma oyunu. Ok tuşları ya da W A S D ile tüm taşları kaydır;
// aynı sayılar çarpışınca birleşir. 2048'e ulaş! U: geri al (bir adım), R: yeniden, Esc: çık.
// Rekor /ev/.2048_rekor dosyasında tutulur. "2048 -d" oyun kurallarını sınar (pencere açmaz).
#include "anka.h"

#define N 4
#define CELL 100
#define GAP 10
#define TOP 70
#define W (N * CELL + (N + 1) * GAP)
#define H (TOP + W)
#define REKOR "/ev/.2048_rekor"

#define C_BG    0x14151F
#define C_BOARD 0x23263A
#define C_EMPTY 0x2C2F45
#define C_TEXT  0xE0DED4
#define C_DIM   0x8D8B85
#define C_DARK  0x14151F

static struct canvas cv;
static int win;
static int b[N][N], prev[N][N];
static int score, prev_score, best;
static bool can_undo, won, kept_going, over;

static uint32_t rnd(uint32_t n) {
    uint32_t r;
    get_random(&r, sizeof r);
    return r % n;
}

// ---- kurallar --------------------------------------------------------------------------

// Bir satırı sola kaydırır (her taş bir hamlede en fazla bir kez birleşir). Kazanılan puanı döndürür.
static int slide_row(int *r, bool *moved) {
    int out[N] = { 0 }, n = 0, gained = 0;
    bool merged = false;
    for (int i = 0; i < N; i++) {
        if (!r[i]) continue;
        if (n && !merged && out[n - 1] == r[i]) { out[n - 1] *= 2; gained += out[n - 1]; merged = true; }
        else { out[n++] = r[i]; merged = false; }
    }
    for (int i = 0; i < N; i++) { if (r[i] != out[i]) *moved = true; r[i] = out[i]; }
    return gained;
}

// dir: 0 sol, 1 sağ, 2 yukarı, 3 aşağı. Tahtada değişiklik olduysa true.
static bool move(int g[N][N], int dir, int *gained) {
    bool moved = false;
    *gained = 0;
    for (int k = 0; k < N; k++) {
        int r[N];
        for (int i = 0; i < N; i++) {
            int j = dir == 1 || dir == 3 ? N - 1 - i : i;
            r[i] = dir < 2 ? g[k][j] : g[j][k];
        }
        *gained += slide_row(r, &moved);
        for (int i = 0; i < N; i++) {
            int j = dir == 1 || dir == 3 ? N - 1 - i : i;
            if (dir < 2) g[k][j] = r[i]; else g[j][k] = r[i];
        }
    }
    return moved;
}

static bool any_move(int g[N][N]) {
    for (int y = 0; y < N; y++)
        for (int x = 0; x < N; x++) {
            if (!g[y][x]) return true;
            if (x + 1 < N && g[y][x] == g[y][x + 1]) return true;
            if (y + 1 < N && g[y][x] == g[y + 1][x]) return true;
        }
    return false;
}

static void add_tile(void) {
    int free_cells[N * N], n = 0;
    for (int i = 0; i < N * N; i++) if (!b[i / N][i % N]) free_cells[n++] = i;
    if (!n) return;
    int c = free_cells[rnd((uint32_t)n)];
    b[c / N][c % N] = rnd(10) ? 2 : 4;
}

// ---- kayıt ----------------------------------------------------------------------------

static void load_best(void) {
    char s[16] = { 0 };
    if (file_read(REKOR, s, sizeof s - 1) > 0) best = atoi(s);
}

static void save_best(void) {
    char s[16];
    int n = snprintf(s, sizeof s, "%d\n", best);
    file_write(REKOR, s, (size_t)n, false);
}

static void reset(void) {
    memset(b, 0, sizeof b);
    score = 0;
    can_undo = won = kept_going = over = false;
    add_tile(); add_tile();
}

// ---- çizim ----------------------------------------------------------------------------

static uint32_t tile_color(int v) {
    switch (v) {
    case 2: return 0xEEE4DA;    case 4: return 0xEDE0C8;
    case 8: return 0xF2B179;    case 16: return 0xF59563;
    case 32: return 0xF67C5F;   case 64: return 0xF65E3B;
    case 128: return 0xEDCF72;  case 256: return 0xEDCC61;
    case 512: return 0xEDC850;  case 1024: return 0xEDC53F;
    case 2048: return 0xF48C06;
    default: return 0x9D4EDD;
    }
}

static void center_text(int y, const char *s, uint32_t color, int scale) {
    cv_text(&cv, (W - cv_text_width(s, scale)) / 2, y, s, color, scale);
}

static void draw(void) {
    char t[64];
    cv_fill(&cv, 0, 0, W, H, C_BG);
    cv_text(&cv, GAP, 12, "2048", 0xF48C06, 2);
    snprintf(t, sizeof t, "Puan %d", score);
    cv_text(&cv, W - GAP - cv_text_width(t, 1), 10, t, C_TEXT, 1);
    snprintf(t, sizeof t, "Rekor %d", best);
    cv_text(&cv, W - GAP - cv_text_width(t, 1), 30, t, C_DIM, 1);
    cv_text(&cv, GAP, 50, "Oklar: kaydır   U: geri al   R: yeniden", C_DIM, 1);
    cv_fill(&cv, 0, TOP, W, W, C_BOARD);
    for (int y = 0; y < N; y++)
        for (int x = 0; x < N; x++) {
            int px = GAP + x * (CELL + GAP), py = TOP + GAP + y * (CELL + GAP), v = b[y][x];
            cv_fill(&cv, px, py, CELL, CELL, v ? tile_color(v) : C_EMPTY);
            if (!v) continue;
            snprintf(t, sizeof t, "%d", v);
            int scale = v < 100 ? 4 : v < 1000 ? 3 : v < 10000 ? 2 : 1;
            int tw = cv_text_width(t, scale);
            cv_text(&cv, px + (CELL - tw) / 2, py + (CELL - 16 * scale) / 2, t, v <= 4 ? C_DARK : 0xFFFFFF, scale);
        }
    if (over || (won && !kept_going)) {
        cv_fill(&cv, W / 2 - 170, TOP + W / 2 - 60, 340, 120, C_BG);
        center_text(TOP + W / 2 - 44, over ? "Hamle kalmadı" : "2048!", 0xF48C06, 2);
        snprintf(t, sizeof t, "Puan %d%s", score, score && score == best ? "  (yeni rekor!)" : "");
        center_text(TOP + W / 2 - 4, t, C_TEXT, 1);
        center_text(TOP + W / 2 + 22, over ? "U: geri al   R: yeniden   Esc: çık" : "Boşluk: devam   R: yeniden", C_DIM, 1);
    }
    win_draw(win, cv.px, W, H);
}

// ---- oyun -----------------------------------------------------------------------------

static void play(int dir) {
    if (over || (won && !kept_going)) return;
    int g[N][N], gained;
    memcpy(g, b, sizeof g);
    if (!move(g, dir, &gained)) return;
    memcpy(prev, b, sizeof prev);
    prev_score = score;
    can_undo = true;
    memcpy(b, g, sizeof b);
    score += gained;
    add_tile();
    if (gained) ses_ton(gained >= 128 ? 880 : 660, 50, 30, DALGA_SINUS, 0);
    if (score > best) { best = score; save_best(); }
    if (!won)
        for (int i = 0; i < N * N; i++)
            if (b[i / N][i % N] >= 2048) { won = true; ses_ton(1320, 300, 50, DALGA_SINUS, 0); }
    if (!any_move(b)) { over = true; ses_ton(220, 300, 50, DALGA_KARE, 0); }
}

static void undo(void) {
    if (!can_undo) return;
    memcpy(b, prev, sizeof b);
    score = prev_score;
    can_undo = over = false;
}

// ---- kural sınaması (2048 -d) ------------------------------------------------------------

static int check_row(const char *name, int a, int bb, int c, int d, int e0, int e1, int e2, int e3, int egain) {
    int g[N][N] = { { a, bb, c, d } }, gained;
    move(g, 0, &gained);
    bool ok = g[0][0] == e0 && g[0][1] == e1 && g[0][2] == e2 && g[0][3] == e3 && gained == egain;
    printf("%s %s: %d %d %d %d (+%d)\n", ok ? "tamam" : "HATA ", name, g[0][0], g[0][1], g[0][2], g[0][3], gained);
    return ok ? 0 : 1;
}

static int self_test(void) {
    int bad = 0;
    bad += check_row("boşluk kapanır ", 0, 2, 0, 2, 4, 0, 0, 0, 4);
    bad += check_row("tek birleşme   ", 2, 2, 2, 0, 4, 2, 0, 0, 4);
    bad += check_row("çift birleşme  ", 2, 2, 2, 2, 4, 4, 0, 0, 8);
    bad += check_row("zincir yok     ", 4, 2, 2, 0, 4, 4, 0, 0, 4);
    bad += check_row("farklılar      ", 2, 4, 8, 16, 2, 4, 8, 16, 0);
    // Sağa kaydırma ve dikey: satır/sütun çevirisi doğru mu
    int g[N][N] = { { 2, 2, 4, 0 }, { 0 }, { 2 }, { 2 } }, gained;
    move(g, 1, &gained);
    bool ok = g[0][3] == 4 && g[0][2] == 4 && g[0][1] == 0 && gained == 4;
    printf("%s sağa kaydırma   : %d %d %d %d\n", ok ? "tamam" : "HATA ", g[0][0], g[0][1], g[0][2], g[0][3]);
    bad += !ok;
    move(g, 3, &gained);    // sütun 3 (sağa kaydırmadan sonra): 4,0,2,2 -> 0,0,4,4
    ok = g[0][3] == 0 && g[1][3] == 0 && g[2][3] == 4 && g[3][3] == 4 && gained == 4;
    printf("%s aşağı kaydırma  : sütun3 %d %d %d %d\n", ok ? "tamam" : "HATA ", g[0][3], g[1][3], g[2][3], g[3][3]);
    bad += !ok;
    int full[N][N] = { { 2, 4, 2, 4 }, { 4, 2, 4, 2 }, { 2, 4, 2, 4 }, { 4, 2, 4, 2 } };
    ok = !any_move(full) && !move(full, 0, &gained);
    printf("%s kilitli tahta   : hamle yok\n", ok ? "tamam" : "HATA ");
    bad += !ok;
    printf(bad ? "%d kural hatalı\n" : "kurallar tamam\n", bad);
    return bad ? 1 : 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "-d")) return self_test();
    win = win_create(W, H, "2048");
    if (win < 0 || !cv_init(&cv, W, H)) { eprintf("Pencere açılamadı\n"); return 1; }
    load_best();
    reset();
    draw();
    for (;;) {
        struct win_event ev;
        if (!win_event(win, &ev, 1000)) continue;
        if (ev.type == EV_CLOSE) return 0;
        if (ev.type != EV_KEY) continue;
        uint32_t k = (uint32_t)ev.a;
        if (k == 27) return 0;
        if (k == 'r' || k == 'R') reset();
        else if (k == 'u' || k == 'U') undo();
        else if (k == ' ' && won && !kept_going) kept_going = true;
        else if (k == TUS_SOL || k == 'a') play(0);
        else if (k == TUS_SAG || k == 'd') play(1);
        else if (k == TUS_YUKARI || k == 'w') play(2);
        else if (k == TUS_ASAGI || k == 's') play(3);
        else continue;
        draw();
    }
}
