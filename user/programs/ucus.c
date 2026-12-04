// Anka Uçuşu: AnkaOS'un ilk oyunu. Yukarı/aşağı ok (ya da W/S) ile ankayı yönet, mavi
// kıvılcımları topla, kırmızı meteorlardan kaç. Boşluk: başla, R: yeniden, Esc: çık.
// FPU kapalı olduğu için tüm fizik sabit noktalı tamsayılarla (1/16 piksel).
#include "anka.h"

#define W 480
#define H 320
#define FP 16                     // sabit nokta ölçeği
#define MAX_OBJ 24
#define STARS 48
#define REKOR_DOSYA "/ev/ucus_rekor.txt"

struct obj { bool alive, spark; int x, y, r, speed; };

static struct canvas cv;
static int win;
static struct obj objs[MAX_OBJ];
static struct { int x, y, speed; uint32_t color; } stars[STARS];
static int bird_y, target_y, lives, score, best, frame, invuln, spawn_timer, state;   // state 0 başlık, 1 oyun, 2 bitti
static uint64_t ms_played;

static int rnd(int lo, int hi) { return lo + (int)(rand() % (uint32_t)(hi - lo + 1)); }

static void load_best(void) {
    char buf[16] = { 0 };
    if (file_read(REKOR_DOSYA, buf, sizeof buf - 1) > 0) best = atoi(buf);
}

static void save_best(void) {
    char buf[16];
    int n = snprintf(buf, sizeof buf, "%d\n", best);
    file_write(REKOR_DOSYA, buf, (size_t)n, false);
}

static void reset(void) {
    for (int i = 0; i < MAX_OBJ; i++) objs[i].alive = false;
    bird_y = target_y = (H / 2) * FP;
    lives = 3;
    score = 0;
    invuln = 0;
    spawn_timer = 0;
    ms_played = 0;
}

static void spawn_object(void) {
    for (int i = 0; i < MAX_OBJ; i++) {
        if (objs[i].alive) continue;
        bool spark = rnd(0, 99) < 35;
        int level = (int)(ms_played / 8000);                     // her 8 sn'de biraz daha hızlı
        objs[i] = (struct obj){ true, spark, (W + 20) * FP, rnd(24, H - 16) * FP,
                                spark ? 6 : rnd(8, 14), (rnd(28, 44) + level * 6) };
        return;
    }
}

static void update(void) {
    frame++;
    for (int i = 0; i < STARS; i++) {                            // paralaks yıldızlar
        stars[i].x -= stars[i].speed;
        if (stars[i].x < 0) { stars[i].x = W * FP; stars[i].y = rnd(0, H - 1); }
    }
    if (state != 1) return;
    ms_played += 33;
    if (frame % 30 == 0) score++;                                // hayatta kalmak da puan
    bird_y += (target_y - bird_y) / 5;                           // hedef yüksekliğe süzül
    if (invuln > 0) invuln--;

    int interval = 22 - (int)(ms_played / 6000);
    if (interval < 8) interval = 8;
    if (++spawn_timer >= interval) { spawn_timer = 0; spawn_object(); }

    int bx = 80, by = bird_y / FP;
    for (int i = 0; i < MAX_OBJ; i++) {
        struct obj *o = &objs[i];
        if (!o->alive) continue;
        o->x -= o->speed;
        if (o->x < -30 * FP) { o->alive = false; continue; }
        int dx = o->x / FP - bx, dy = o->y / FP - by, rr = o->r + 10;
        if (dx * dx + dy * dy > rr * rr) continue;
        o->alive = false;
        if (o->spark) {
            score += 10;
            ses_ton(1320, 60, 35, DALGA_SINUS, 0);              // kıvılcım: iki parlak nota
            ses_ton(1760, 90, 35, DALGA_SINUS, 60);
        } else if (invuln == 0) {
            lives--;
            invuln = 45;                                         // 1.5 sn dokunulmazlık
            ses_ton(110, 220, 55, DALGA_GURULTU, 0);             // çarpma: gürültü + alçak ton
            ses_ton(90, 220, 45, DALGA_KARE, 0);
            if (lives <= 0) {
                state = 2;
                if (score > best) { best = score; save_best(); }
                static const int down[] = { 659, 523, 392, 262 };   // oyun bitti: inen melodi
                for (int k = 0; k < 4; k++) ses_ton(down[k], 160, 45, DALGA_KARE, 250 + k * 180);
            }
        }
    }
}

static void draw_bird(int x, int y) {
    if (invuln > 0 && (frame / 3) % 2) return;                   // çarpınca yanıp söner
    for (int k = 1; k <= 5; k++) {                               // alev kuyruğu
        uint32_t c = k < 3 ? 0xFFD166 : (k < 5 ? 0xF48C06 : 0xEF476F);
        cv_disc(&cv, x - 8 - k * 6 + rnd(-1, 1), y + rnd(-2, 2), 7 - k, c);
    }
    cv_disc(&cv, x, y, 10, 0xF48C06);                            // gövde
    int wing = (frame / 4) % 2 ? -7 : 3;                         // kanat çırpma
    cv_fill(&cv, x - 6, y + wing, 12, 4, 0xE85D04);
    cv_disc(&cv, x + 10, y - 4, 6, 0xFFD166);                    // baş
    cv_fill(&cv, x + 15, y - 5, 5, 2, 0xFFFFFF);                 // gaga
    cv_disc(&cv, x + 12, y - 6, 1, 0x101018);                    // göz
}

static void center_text(int y, const char *s, uint32_t c, int scale) {
    cv_text(&cv, (W - cv_text_width(s, scale)) / 2, y, s, c, scale);
}

static void render(void) {
    for (int y = 0; y < H; y++) {                                // gece göğü gradyanı
        uint32_t r = (uint32_t)(0x10 + y * 0x20 / H), g = (uint32_t)(0x12 + y * 0x08 / H), b = (uint32_t)(0x2A + y * 0x30 / H);
        cv_fill(&cv, 0, y, W, 1, r << 16 | g << 8 | b);
    }
    for (int i = 0; i < STARS; i++) cv_fill(&cv, stars[i].x / FP, stars[i].y, stars[i].speed > 20 ? 2 : 1, 1, stars[i].color);

    for (int i = 0; i < MAX_OBJ; i++) {
        struct obj *o = &objs[i];
        if (!o->alive) continue;
        int x = o->x / FP, y = o->y / FP;
        if (o->spark) {
            cv_disc(&cv, x, y, o->r + 3, 0x1F4E79);
            cv_disc(&cv, x, y, o->r, 0x4CC9F0);
            cv_disc(&cv, x, y, 2, 0xFFFFFF);
        } else {
            for (int k = 1; k <= 3; k++) cv_disc(&cv, x + k * 7, y, o->r - k * 3, k == 1 ? 0xEF476F : 0x9D0208);
            cv_disc(&cv, x, y, o->r, 0x6A040F);
            cv_disc(&cv, x - 2, y - 2, o->r / 2, 0xD00000);
        }
    }
    draw_bird(80, bird_y / FP);

    char buf[48];
    snprintf(buf, sizeof buf, "Puan %d", score);
    cv_text(&cv, 10, 8, buf, 0xFFFFFF, 1);
    snprintf(buf, sizeof buf, "Rekor %d", best);
    cv_text(&cv, W - cv_text_width(buf, 1) - 10, 8, buf, 0xFFD166, 1);
    for (int i = 0; i < lives; i++) cv_disc(&cv, 110 + i * 14, 15, 5, 0xEF476F);

    if (state == 0) {
        cv_fill(&cv, 60, 90, W - 120, 140, 0x14151F);
        center_text(104, "Anka Uçuşu", 0xF48C06, 3);
        center_text(164, "Yukarı/aşağı ok (ya da W/S) ile yönet", 0xE0DED4, 1);
        center_text(182, "Mavi kıvılcım: +10   Kırmızı meteor: -1 can", 0x8D8B85, 1);
        center_text(204, "Başlamak için boşluk", 0x4CC9F0, 1);
    } else if (state == 2) {
        cv_fill(&cv, 80, 100, W - 160, 120, 0x14151F);
        center_text(112, "Oyun bitti", 0xEF476F, 2);
        snprintf(buf, sizeof buf, "Puan: %d   Rekor: %d", score, best);
        center_text(156, buf, 0xFFFFFF, 1);
        center_text(186, "R: yeniden   Esc: çık", 0x8D8B85, 1);
    }
    win_draw(win, cv.px, W, H);
}

int main(void) {
    win = win_create(W, H, "Anka Uçuşu");
    if (win < 0 || !cv_init(&cv, W, H)) { printf("Pencere açılamadı\n"); return 1; }
    uint8_t seed[4];
    get_random(seed, 4);
    srand((uint32_t)seed[0] | (uint32_t)seed[1] << 8 | (uint32_t)seed[2] << 16 | (uint32_t)seed[3] << 24 | 1);
    for (int i = 0; i < STARS; i++) {
        stars[i].x = rnd(0, W - 1) * FP;
        stars[i].y = rnd(0, H - 1);
        stars[i].speed = rnd(4, 32);
        stars[i].color = stars[i].speed > 20 ? 0xFFFFFF : 0x8D8BA5;
    }
    load_best();
    reset();

    for (;;) {
        uint64_t start = uptime_ms();
        struct win_event ev;
        while (win_event(win, &ev, 0)) {
            if (ev.type == EV_CLOSE) return 0;
            if (ev.type != EV_KEY) continue;
            uint32_t k = (uint32_t)ev.a;
            if (k == 27) return 0;                                   // Esc
            if (state == 0 && k == ' ') { state = 1; ses_ton(784, 80, 35, DALGA_KARE, 0); ses_ton(1047, 120, 35, DALGA_KARE, 90); }
            else if (state == 2 && (k == 'r' || k == 'R')) { reset(); state = 1; }
            else if (state == 1) {
                if (k == TUS_YUKARI || k == 'w' || k == 'W') target_y -= 36 * FP;
                if (k == TUS_ASAGI || k == 's' || k == 'S') target_y += 36 * FP;
                if (target_y < 24 * FP) target_y = 24 * FP;
                if (target_y > (H - 20) * FP) target_y = (H - 20) * FP;
            }
        }
        update();
        render();
        uint64_t spent = uptime_ms() - start;
        if (spent < 33) sleep_ms(33 - spent);                         // ~30 kare/sn
    }
}
