// yilan: pencerede yılan oyunu. Ok tuşları ya da W A S D ile yön ver, yemi ye, uzadıkça hızlanır.
// Boşluk: duraklat, R: yeniden başla, Esc: çık. Rekor /ev/.yilan_rekor dosyasında tutulur.
#include "anka.h"

#define CELL 20
#define GW 30
#define GH 20
#define TOP 40
#define W (GW * CELL)
#define H (GH * CELL + TOP)
#define MAXLEN (GW * GH)
#define REKOR "/ev/.yilan_rekor"

#define C_BG    0x14151F
#define C_GRID  0x1B1D2A
#define C_HEAD  0xF48C06
#define C_BODY  0xE85D04
#define C_FOOD  0x06D6A0
#define C_TEXT  0xE0DED4
#define C_DIM   0x8D8B85

static struct canvas cv;
static int win;
static int sx[MAXLEN], sy[MAXLEN], len;     // [0] baş
static int dx, dy, ndx, ndy;                // yön; sıradaki yön (bir adımda iki dönüş olmasın)
static int fx, fy;
static int score, best;
static bool paused, over;

static uint32_t rnd(uint32_t n) {
    uint32_t r;
    get_random(&r, sizeof r);
    return r % n;
}

static bool on_snake(int x, int y) {
    for (int i = 0; i < len; i++) if (sx[i] == x && sy[i] == y) return true;
    return false;
}

static void place_food(void) {
    do { fx = (int)rnd(GW); fy = (int)rnd(GH); } while (on_snake(fx, fy));
}

static void load_best(void) {
    char b[16] = { 0 };
    if (file_read(REKOR, b, sizeof b - 1) > 0) best = atoi(b);
}

static void save_best(void) {
    char b[16];
    int n = snprintf(b, sizeof b, "%d\n", best);
    file_write(REKOR, b, (size_t)n, false);
}

static void reset(void) {
    len = 4;
    for (int i = 0; i < len; i++) { sx[i] = GW / 2 - i; sy[i] = GH / 2; }
    dx = ndx = 1; dy = ndy = 0;
    score = 0;
    paused = over = false;
    place_food();
}

static int step_ms(void) {
    int ms = 140 - score * 3;
    return ms < 55 ? 55 : ms;
}

static void step(void) {
    dx = ndx; dy = ndy;
    int nx = sx[0] + dx, ny = sy[0] + dy;
    bool grow = nx == fx && ny == fy;
    // Kuyruk bu adımda çekileceği için kuyruğun ucuna girmek serbest (büyümüyorsa)
    bool hit = nx < 0 || ny < 0 || nx >= GW || ny >= GH;
    for (int i = 0; i < len - (grow ? 0 : 1) && !hit; i++) if (sx[i] == nx && sy[i] == ny) hit = true;
    if (hit) {
        over = true;
        ses_ton(220, 300, 50, DALGA_KARE, 0);
        ses_ton(150, 400, 50, DALGA_KARE, 250);
        if (score > best) { best = score; save_best(); }
        return;
    }
    if (grow && len < MAXLEN) len++;
    for (int i = len - 1; i > 0; i--) { sx[i] = sx[i - 1]; sy[i] = sy[i - 1]; }
    sx[0] = nx; sy[0] = ny;
    if (grow) {
        score++;
        ses_ton(880, 60, 40, DALGA_SINUS, 0);
        ses_ton(1320, 80, 40, DALGA_SINUS, 60);
        if (len < MAXLEN) place_food();
    }
}

static void center_text(int y, const char *s, uint32_t color, int scale) {
    cv_text(&cv, (W - cv_text_width(s, scale)) / 2, y, s, color, scale);
}

static void draw(void) {
    cv_fill(&cv, 0, 0, W, H, C_BG);
    char t[64];
    snprintf(t, sizeof t, "Puan %d", score);
    cv_text(&cv, 12, 12, t, C_TEXT, 1);
    snprintf(t, sizeof t, "Rekor %d", best);
    cv_text(&cv, W - 12 - cv_text_width(t, 1), 12, t, C_DIM, 1);
    center_text(12, "Yılan", C_HEAD, 1);
    for (int y = 0; y < GH; y++)
        for (int x = (y & 1); x < GW; x += 2) cv_fill(&cv, x * CELL, TOP + y * CELL, CELL, CELL, C_GRID);
    cv_disc(&cv, fx * CELL + CELL / 2, TOP + fy * CELL + CELL / 2, CELL / 2 - 3, C_FOOD);
    for (int i = len - 1; i >= 0; i--)
        cv_fill(&cv, sx[i] * CELL + 1, TOP + sy[i] * CELL + 1, CELL - 2, CELL - 2, i ? C_BODY : C_HEAD);
    if (over) {
        cv_fill(&cv, W / 2 - 170, TOP + 120, 340, 110, 0x23263A);
        center_text(TOP + 136, "Oyun bitti", C_HEAD, 2);
        snprintf(t, sizeof t, "Puan %d%s", score, score && score == best ? "  (yeni rekor!)" : "");
        center_text(TOP + 176, t, C_TEXT, 1);
        center_text(TOP + 200, "R: yeniden   Esc: çık", C_DIM, 1);
    } else if (paused) {
        center_text(TOP + 160, "Duraklatıldı (boşluk)", C_TEXT, 1);
    }
    win_draw(win, cv.px, W, H);
}

static void turn(int x, int y) {
    if (x == -dx && y == -dy) return;       // geri dönülmez
    ndx = x; ndy = y;
}

int main(void) {
    win = win_create(W, H, "Yılan");
    if (win < 0 || !cv_init(&cv, W, H)) { eprintf("Pencere açılamadı\n"); return 1; }
    load_best();
    reset();
    uint64_t next = uptime_ms() + (uint64_t)step_ms();
    draw();
    for (;;) {
        uint64_t now = uptime_ms();
        uint32_t wait = next > now ? (uint32_t)(next - now) : 0;
        struct win_event ev;
        if (win_event(win, &ev, wait)) {
            if (ev.type == EV_CLOSE) return 0;
            if (ev.type != EV_KEY) continue;
            uint32_t k = (uint32_t)ev.a;
            if (k == 27) return 0;
            if (k == 'r' || k == 'R') { reset(); draw(); continue; }
            if (k == ' ' && !over) { paused = !paused; draw(); continue; }
            if (k == TUS_YUKARI || k == 'w') turn(0, -1);
            else if (k == TUS_ASAGI || k == 's') turn(0, 1);
            else if (k == TUS_SOL || k == 'a') turn(-1, 0);
            else if (k == TUS_SAG || k == 'd') turn(1, 0);
            continue;
        }
        next = uptime_ms() + (uint64_t)step_ms();
        if (!paused && !over) { step(); draw(); }
    }
}
