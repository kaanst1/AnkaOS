// mayin: pencerede mayın tarlası. Sol tık: aç, sağ tık: bayrak. Açık bir sayıya tıklamak, çevresindeki
// bayrak sayısı tutuyorsa kalan komşuları açar. Klavye: oklar gez, boşluk/Enter aç, F bayrak.
// 1/2/3: kolay (9x9, 10) / orta (16x16, 40) / zor (24x16, 70). R: yeniden, Esc: çık.
// İlk açılan kare ve çevresi hiçbir zaman mayın değildir. En iyi süreler /ev/.mayin_rekor dosyasında.
// "mayin -d" kuralları sınar (pencere açmaz).
#include "anka.h"

#define MAXW 24
#define MAXH 16
#define CELL 28
#define TOP 60
#define PAD 10
#define REKOR "/ev/.mayin_rekor"

#define C_BG     0x14151F
#define C_HIDDEN 0x4B5277
#define C_HILITE 0x6B739E
#define C_SHADOW 0x30354F
#define C_OPEN   0x1C1E2C
#define C_GRID   0x2A2D42
#define C_TEXT   0xE0DED4
#define C_DIM    0x8D8B85
#define C_MINE   0xE5484D
#define C_FLAG   0xF48C06
#define C_CURSOR 0xF2D06B

static const struct { int w, h, mines; const char *name; } levels[3] = {
    { 9, 9, 10, "Kolay" }, { 16, 16, 40, "Orta" }, { 24, 16, 70, "Zor" },
};
static const uint32_t num_color[9] = { 0, 0x6CA6FF, 0x6BCB77, 0xFF6B6B, 0xB48CFF, 0xFFB347, 0x4DD0E1, 0xE0DED4, 0x8D8B85 };

static int level, gw, gh, nmines;
static bool mine[MAXH][MAXW], open_[MAXH][MAXW], flag[MAXH][MAXW];
static int adj[MAXH][MAXW];
static bool placed, lost, won;
static int opened, flags, cx, cy, boom_x = -1, boom_y = -1;
static uint64_t t_start, t_end;
static int best[3];

static struct canvas cv;
static int win, W, H, ox;          // ox: tahtanın soldan kayması (ortalama)

static uint32_t rnd(uint32_t n) {
    uint32_t r;
    get_random(&r, sizeof r);
    return r % n;
}

// ---- kurallar --------------------------------------------------------------------------

static bool inside(int x, int y) { return x >= 0 && y >= 0 && x < gw && y < gh; }

static void count_adj(void) {
    for (int y = 0; y < gh; y++)
        for (int x = 0; x < gw; x++) {
            int n = 0;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++)
                    if ((dx || dy) && inside(x + dx, y + dy) && mine[y + dy][x + dx]) n++;
            adj[y][x] = n;
        }
}

static void new_game(int lv) {
    level = lv;
    gw = levels[lv].w;
    gh = levels[lv].h;
    nmines = levels[lv].mines;
    memset(mine, 0, sizeof mine);
    memset(open_, 0, sizeof open_);
    memset(flag, 0, sizeof flag);
    placed = lost = won = false;
    opened = flags = 0;
    cx = gw / 2;
    cy = gh / 2;
    boom_x = boom_y = -1;
    t_start = t_end = 0;
}

// Mayınları ilk açılan karenin (sx, sy) çevresi dışına dağıtır
static void place_mines(int sx, int sy) {
    int cells[MAXW * MAXH], n = 0;
    for (int y = 0; y < gh; y++)
        for (int x = 0; x < gw; x++)
            if (x < sx - 1 || x > sx + 1 || y < sy - 1 || y > sy + 1) cells[n++] = y * MAXW + x;
    for (int i = 0; i < nmines && n > 0; i++) {
        int k = (int)rnd((uint32_t)n);
        int c = cells[k];
        cells[k] = cells[--n];
        mine[c / MAXW][c % MAXW] = true;
    }
    count_adj();
    placed = true;
    t_start = uptime_ms();
}

static void check_win(void) {
    if (!lost && opened == gw * gh - nmines) {
        won = true;
        t_end = uptime_ms();
        for (int y = 0; y < gh; y++) for (int x = 0; x < gw; x++) if (mine[y][x] && !flag[y][x]) { flag[y][x] = true; flags++; }
    }
}

// Kareyi açar; 0 ise çevresi de açılır (yığıtla, özyinelemesiz)
static void reveal(int x, int y) {
    static int stack[MAXW * MAXH];
    int sp = 0;
    if (!inside(x, y) || open_[y][x] || flag[y][x]) return;
    if (mine[y][x]) {
        lost = true;
        boom_x = x;
        boom_y = y;
        t_end = uptime_ms();
        return;
    }
    open_[y][x] = true;
    opened++;
    stack[sp++] = y * MAXW + x;
    while (sp) {
        int c = stack[--sp], px = c % MAXW, py = c / MAXW;
        if (adj[py][px]) continue;
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++) {
                int nx = px + dx, ny = py + dy;
                if (!inside(nx, ny) || open_[ny][nx] || flag[ny][nx] || mine[ny][nx]) continue;
                open_[ny][nx] = true;
                opened++;
                stack[sp++] = ny * MAXW + nx;
            }
    }
}

static void act_open(int x, int y) {
    if (lost || won || !inside(x, y)) return;
    if (!placed) place_mines(x, y);
    if (open_[y][x]) {
        // Akor: çevredeki bayraklar sayıyı tutuyorsa bayraksız komşuları aç
        int f = 0;
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++)
                if (inside(x + dx, y + dy) && flag[y + dy][x + dx]) f++;
        if (!adj[y][x] || f != adj[y][x]) return;
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++)
                if (dx || dy) reveal(x + dx, y + dy);
    } else reveal(x, y);
    check_win();
}

static void act_flag(int x, int y) {
    if (lost || won || !inside(x, y) || open_[y][x]) return;
    flag[y][x] = !flag[y][x];
    flags += flag[y][x] ? 1 : -1;
}

// ---- kayıt ----------------------------------------------------------------------------

static void load_best(void) {
    char s[64] = { 0 };
    if (file_read(REKOR, s, sizeof s - 1) <= 0) return;
    const char *p = s;
    for (int i = 0; i < 3 && *p; i++) {
        best[i] = atoi(p);
        while (*p && *p != ' ' && *p != '\n') p++;
        while (*p == ' ' || *p == '\n') p++;
    }
}

static void save_best(void) {
    char s[64];
    int n = snprintf(s, sizeof s, "%d %d %d\n", best[0], best[1], best[2]);
    file_write(REKOR, s, (size_t)n, false);
}

// ---- çizim ----------------------------------------------------------------------------

static int elapsed(void) {
    if (!t_start) return 0;
    return (int)(((t_end ? t_end : uptime_ms()) - t_start) / 1000);
}

static void draw(void) {
    char t[80];
    ox = (W - gw * CELL) / 2;
    cv_fill(&cv, 0, 0, W, H, C_BG);
    cv_text(&cv, PAD, 8, "Mayın", C_FLAG, 2);
    snprintf(t, sizeof t, "%s  Mayın %d  Süre %d", levels[level].name, nmines - flags, elapsed());
    cv_text(&cv, W - PAD - cv_text_width(t, 1), 14, t, C_TEXT, 1);
    if (best[level]) snprintf(t, sizeof t, "Rekor %d sn", best[level]);
    else snprintf(t, sizeof t, "Rekor yok");
    cv_text(&cv, W - PAD - cv_text_width(t, 1), 36, t, C_DIM, 1);
    const char *msg = lost ? "Mayına bastın! R: yeniden" : won ? "Kazandın! R: yeniden" : "Sağ tık/F: bayrak  1-3: zorluk";
    cv_text(&cv, PAD, 36, msg, lost ? C_MINE : won ? 0x6BCB77 : C_DIM, 1);
    for (int y = 0; y < gh; y++)
        for (int x = 0; x < gw; x++) {
            int px = ox + x * CELL, py = TOP + y * CELL;
            bool cur = x == cx && y == cy;
            if (cur) cv_fill(&cv, px, py, CELL, CELL, C_CURSOR);
            int in = cur ? 2 : 1;
            bool show_mine = mine[y][x] && (lost || won);
            int cs = CELL - 2 * in;
            if (open_[y][x] || (x == boom_x && y == boom_y)) {
                cv_fill(&cv, px + in, py + in, cs, cs, C_GRID);
                cv_fill(&cv, px + in, py + in, cs - 1, cs - 1, x == boom_x && y == boom_y ? C_MINE : C_OPEN);
            } else {                                  // kabarık kapalı kare
                cv_fill(&cv, px + in, py + in, cs, cs, C_SHADOW);
                cv_fill(&cv, px + in, py + in, cs - 2, cs - 2, C_HILITE);
                cv_fill(&cv, px + in + 2, py + in + 2, cs - 4, cs - 4, C_HIDDEN);
            }
            if (open_[y][x] && adj[y][x]) {
                t[0] = (char)('0' + adj[y][x]);
                t[1] = 0;
                cv_text(&cv, px + (CELL - 8) / 2, py + (CELL - 16) / 2, t, num_color[adj[y][x]], 1);
            } else if (flag[y][x]) {
                bool wrong = lost && !mine[y][x];
                cv_fill(&cv, px + 9, py + 6, 2, 16, C_TEXT);
                cv_fill(&cv, px + 11, py + 6, 9, 7, wrong ? C_DIM : C_FLAG);
            } else if (show_mine) {
                cv_disc(&cv, px + CELL / 2, py + CELL / 2, 7, x == boom_x && y == boom_y ? 0x000000 : C_MINE);
            }
        }
    win_draw(win, cv.px, W, H);
}

// Pencere tahtanın boyutunda: zorluk değişince kapatılıp yeniden açılır
static bool open_window(void) {
    if (win >= 0) { close(win); free(cv.px); }
    W = PAD * 2 + gw * CELL;
    if (W < 420) W = 420;
    H = TOP + gh * CELL + PAD;
    win = win_create(W, H, "Mayın");
    return win >= 0 && cv_init(&cv, W, H);
}

// ---- kural sınaması (mayin -d) ----------------------------------------------------------

static int self_test(void) {
    int bad = 0;
    // 9x9, tek mayın köşede (8,8): (0,0) açılınca mayın dışındaki her şey açılır, oyun kazanılır
    new_game(0);
    nmines = 1;
    mine[8][8] = true;
    count_adj();
    placed = true;
    t_start = 1;
    act_open(0, 0);
    bool ok = opened == 80 && won && !lost && adj[7][7] == 1 && adj[0][0] == 0;
    printf("%s yayılarak açılma : %d kare açık, %s\n", ok ? "tamam" : "HATA ", opened, won ? "kazanıldı" : "sürüyor");
    bad += !ok;
    // Mayına basmak kaybettirir; bayraklı kare açılmaz
    new_game(0);
    nmines = 2;
    mine[0][0] = mine[0][2] = true;
    count_adj();
    placed = true;
    act_flag(0, 0);
    act_open(0, 0);
    ok = !lost && !open_[0][0] && flags == 1;
    printf("%s bayrak korur      : %s\n", ok ? "tamam" : "HATA ", lost ? "patladı" : "kapalı kaldı");
    bad += !ok;
    act_open(1, 0);                                  // sayı 2: yalnız o kare açılır
    ok = open_[0][1] && adj[0][1] == 2 && !open_[1][1];
    printf("%s sayı kare         : (1,0) = %d\n", ok ? "tamam" : "HATA ", adj[0][1]);
    bad += !ok;
    act_flag(2, 0);
    act_open(1, 0);                                  // akor: iki bayrak = 2, komşular açılır
    ok = !lost && open_[1][0] && open_[1][1] && open_[1][2];
    printf("%s akor açma         : %s\n", ok ? "tamam" : "HATA ", lost ? "patladı" : "komşular açıldı");
    bad += !ok;
    act_open(2, 0);                                  // bayraklı: açılmaz
    ok = !lost;
    act_flag(2, 0);
    act_open(2, 0);
    ok = ok && lost && boom_x == 2 && boom_y == 0;
    printf("%s mayına basmak     : %s\n", ok ? "tamam" : "HATA ", lost ? "kaybedildi" : "sürüyor");
    bad += !ok;
    // İlk tık güvenli: mayınlar ilk karenin çevresine konmaz; sayı doğru
    int safe_bad = 0;
    for (int k = 0; k < 20; k++) {
        new_game(2);
        place_mines(5, 5);
        int n = 0;
        for (int y = 0; y < gh; y++) for (int x = 0; x < gw; x++) n += mine[y][x];
        for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) safe_bad += mine[5 + dy][5 + dx];
        if (n != nmines) safe_bad++;
    }
    ok = !safe_bad;
    printf("%s ilk tık güvenli   : 20 tahta, %d sorun\n", ok ? "tamam" : "HATA ", safe_bad);
    bad += !ok;
    printf(bad ? "%d kural hatalı\n" : "kurallar tamam\n", bad);
    return bad ? 1 : 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "-d")) return self_test();
    load_best();
    new_game(0);
    win = -1;
    if (!open_window()) { eprintf("Pencere açılamadı\n"); return 1; }
    draw();
    int shown = -1;
    for (;;) {
        struct win_event ev;
        if (!win_event(win, &ev, 250)) {
            if (placed && !lost && !won && elapsed() != shown) { shown = elapsed(); draw(); }
            continue;
        }
        if (ev.type == EV_CLOSE) return 0;
        bool was_won = won, was_lost = lost;
        if (ev.type == EV_DOWN) {
            int x = (ev.a - ox) / CELL, y = (ev.b - TOP) / CELL;
            if (ev.a < ox || ev.b < TOP || !inside(x, y)) continue;
            cx = x;
            cy = y;
            if (ev.c & 2) act_flag(x, y);
            else if (ev.c & 1) act_open(x, y);
        } else if (ev.type == EV_KEY) {
            uint32_t k = (uint32_t)ev.a;
            if (k == 27) return 0;
            if (k == 'r' || k == 'R') new_game(level);
            else if (k >= '1' && k <= '3') {
                int lv = (int)(k - '1');
                bool resize = levels[lv].w != gw || levels[lv].h != gh;
                new_game(lv);
                if (resize && !open_window()) return 1;
            }
            else if (k == TUS_SOL && cx > 0) cx--;
            else if (k == TUS_SAG && cx < gw - 1) cx++;
            else if (k == TUS_YUKARI && cy > 0) cy--;
            else if (k == TUS_ASAGI && cy < gh - 1) cy++;
            else if (k == ' ' || k == '\n' || k == '\r') act_open(cx, cy);
            else if (k == 'f' || k == 'F') act_flag(cx, cy);
            else continue;
        } else continue;
        if (won && !was_won) {
            int s = elapsed();
            if (!best[level] || s < best[level]) { best[level] = s ? s : 1; save_best(); }
            ses_ton(1320, 250, 40, DALGA_SINUS, 0);
        }
        if (lost && !was_lost) ses_ton(160, 300, 50, DALGA_KARE, 0);
        draw();
    }
}
