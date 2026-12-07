// Resim: resim görüntüleyici. PNG (8 bit gri/RGB/RGBA/paletli, 1-8 bit palet, taramasız),
// JPEG (temel), BMP (24/32 bit sıkıştırmasız) ve PPM (P6). Çözücüler libanka'da (user/lib/resimcoz.c).
//   resim dosya            pencerede göster
//   resim -b dosya         pencere açmadan bilgi: boyut, biçim, piksel özeti (testler için)
// Tuşlar: + / - yakınlaştır, 0 sığdır, 1 gerçek boyut, oklar kaydır (büyütülmüşken),
//         Sayfa Aşağı / Yukarı: klasördeki sonraki / önceki resim, Esc çık.
#include "anka.h"

#define MAX_FILE (24u << 20)
#define MAX_PIXELS (4096u * 4096u)
#define WIN_MAX_W 960
#define WIN_MAX_H 640
#define BAR 22

static char err[96];

static bool fail(const char *m) { snprintf(err, sizeof err, "%s", m); return false; }

// Saydam pikseller koyu dama tahtası üzerine karıştırılır
static uint32_t blend(int x, int y, uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
    uint32_t bg = ((x >> 3) + (y >> 3)) & 1 ? 0x3A3D5C : 0x2B2D42;
    uint32_t br = bg >> 16 & 0xFF, bgc = bg >> 8 & 0xFF, bb = bg & 0xFF;
    r = (r * a + br * (255 - a)) / 255;
    g = (g * a + bgc * (255 - a)) / 255;
    b = (b * a + bb * (255 - a)) / 255;
    return r << 16 | g << 8 | b;
}

static bool load(const char *path, struct anka_image *im) {
    memset(im, 0, sizeof *im);
    struct anka_stat st;
    if (stat(path, &st) < 0 || st.type) return fail("dosya bulunamadı");
    if (st.size > MAX_FILE) return fail("dosya çok büyük (en fazla 24 MiB)");
    uint8_t *d = malloc(st.size + 1);
    if (!d) return fail("bellek yetersiz");
    long n = file_read(path, d, st.size);
    bool ok = n >= 0 && image_decode(d, (size_t)n, im, MAX_PIXELS);
    if (!ok) fail(n < 0 ? "dosya okunamadı" : image_error());
    free(d);
    if (!ok) return false;
    for (int y = 0; y < im->h; y++)                     // saydamlık: dama tahtası
        for (int x = 0; x < im->w; x++) {
            uint32_t *p = &im->px[(size_t)y * (size_t)im->w + (size_t)x], a = *p >> 24;
            *p = a == 255 ? *p & 0xFFFFFF : blend(x, y, *p >> 16 & 0xFF, *p >> 8 & 0xFF, *p & 0xFF, a);
        }
    return true;
}

// ---- pencere --------------------------------------------------------------------------

static struct canvas cv;
static int win, ww, wh;
static struct anka_image img;
static char path[192], dir[192];
static int zoom;          // yüzde; 0 = sığdır
static int panx, pany;

static int fit_zoom(void) {
    int zx = (ww * 100) / img.w, zy = ((wh - BAR) * 100) / img.h;
    int z = zx < zy ? zx : zy;
    return z > 100 ? 100 : z < 1 ? 1 : z;
}

static void draw(void) {
    cv_fill(&cv, 0, 0, ww, wh, 0x14151F);
    int z = zoom ? zoom : fit_zoom();
    int dw = img.w * z / 100, dh = img.h * z / 100;
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    int vh = wh - BAR;
    if (panx > dw - ww) panx = dw - ww;
    if (pany > dh - vh) pany = dh - vh;
    if (panx < 0) panx = 0;
    if (pany < 0) pany = 0;
    int ox = dw < ww ? (ww - dw) / 2 : -panx, oy = dh < vh ? (vh - dh) / 2 : -pany;
    for (int y = 0; y < vh; y++) {
        int sy = y - oy;
        if (sy < 0 || sy >= dh) continue;
        const uint32_t *src = img.px + (size_t)(sy * img.h / dh) * (size_t)img.w;
        uint32_t *dst = cv.px + (size_t)y * (size_t)ww;
        for (int x = 0; x < ww; x++) {
            int sx = x - ox;
            if (sx >= 0 && sx < dw) dst[x] = src[sx * img.w / dw];
        }
    }
    cv_fill(&cv, 0, wh - BAR, ww, BAR, 0x2B2D42);
    char st[256];
    const char *name = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
    snprintf(st, sizeof st, "%s   %dx%d %s   %%%d%s", name, img.w, img.h, img.fmt, z, zoom ? "" : " (sığdır)");
    int used = 8 + cv_text(&cv, 8, wh - BAR + 3, st, 0xE0DED4, 1);
    // Yardım: sığan en uzun hâli (dar pencerede kısa ya da hiç)
    static const char *helps[] = { "+/- yakınlaş  0 sığdır  PgDn/PgUp sonraki", "+/-  0  PgDn/PgUp" };
    for (int i = 0; i < 2; i++) {
        int hw = cv_text_width(helps[i], 1);
        if (used + 24 + hw <= ww - 8) { cv_text(&cv, ww - 8 - hw, wh - BAR + 3, helps[i], 0x8D8B85, 1); break; }
    }
    win_draw(win, cv.px, ww, wh);
}

static bool is_image(const char *n) {
    size_t l = strlen(n);
    if (l < 4) return false;
    const char *e = n + l - 4;
    return !strcmp(e, ".png") || !strcmp(e, ".PNG") || !strcmp(e, ".bmp") || !strcmp(e, ".BMP") ||
           !strcmp(e, ".ppm") || !strcmp(e, ".PPM") || !strcmp(e, ".jpg") || !strcmp(e, ".JPG") ||
           (l >= 5 && (!strcmp(n + l - 5, ".jpeg") || !strcmp(n + l - 5, ".JPEG")));
}

// Klasördeki sonraki/önceki resim (ada göre)
static bool neighbor(int dirn, char *out, size_t n) {
    static struct anka_dirent e[256];
    long cnt = readdir(dir, e, 256);
    const char *cur = strrchr(path, '/') + 1;
    const char *best = NULL;
    for (long i = 0; i < cnt; i++) {
        if (e[i].type || !is_image(e[i].name)) continue;
        int c = strcmp(e[i].name, cur);
        if ((dirn > 0 && c > 0 && (!best || strcmp(e[i].name, best) < 0)) ||
            (dirn < 0 && c < 0 && (!best || strcmp(e[i].name, best) > 0))) best = e[i].name;
    }
    if (!best) return false;
    snprintf(out, n, "%s%s%s", dir, strcmp(dir, "/") ? "/" : "", best);
    return true;
}

static void open_path(const char *p) {
    if (p[0] == '/') snprintf(path, sizeof path, "%s", p);
    else {
        char cwd[128];
        if (getcwd(cwd, sizeof cwd) < 0) snprintf(cwd, sizeof cwd, "/");
        snprintf(path, sizeof path, "%s%s%s", cwd, strcmp(cwd, "/") ? "/" : "", p);
    }
    snprintf(dir, sizeof dir, "%s", path);
    char *s = strrchr(dir, '/');
    if (s == dir) dir[1] = 0; else *s = 0;
}

int main(int argc, char **argv) {
    bool info = argc > 2 && !strcmp(argv[1], "-b");
    if (argc < 2 || (argc < 3 && info)) { eprintf("Kullanım: resim [-b] dosya.png|.jpg|.bmp|.ppm\n"); return 1; }
    open_path(argv[info ? 2 : 1]);
    if (!load(path, &img)) { eprintf("resim: %s: %s\n", path, err); return 1; }
    if (info) {
        uint32_t h = 2166136261u;              // FNV-1a: R, G, B baytları satır satır
        for (size_t i = 0; i < (size_t)img.w * (size_t)img.h; i++)
            for (int sh = 16; sh >= 0; sh -= 8) { h ^= img.px[i] >> sh & 0xFF; h *= 16777619u; }
        printf("%s %dx%d özet %08x\n", img.fmt, img.w, img.h, h);
        // 4x4 ızgara hücrelerinin ortalama rengi (kayıplı JPEG'i başka çözücüyle karşılaştırmak için)
        printf("ızgara");
        for (int gy = 0; gy < 4; gy++)
            for (int gx = 0; gx < 4; gx++) {
                int x0 = img.w * gx / 4, x1 = img.w * (gx + 1) / 4, y0 = img.h * gy / 4, y1 = img.h * (gy + 1) / 4;
                uint64_t r = 0, g = 0, b = 0, n = 0;
                for (int y = y0; y < y1; y++)
                    for (int x = x0; x < x1; x++) {
                        uint32_t c = img.px[(size_t)y * (size_t)img.w + (size_t)x];
                        r += c >> 16 & 0xFF; g += c >> 8 & 0xFF; b += c & 0xFF; n++;
                    }
                if (!n) n = 1;
                printf(" %lu,%lu,%lu", (unsigned long)(r / n), (unsigned long)(g / n), (unsigned long)(b / n));
            }
        printf("\n");
        return 0;
    }
    ww = WIN_MAX_W; wh = WIN_MAX_H;
    if (img.w <= ww && img.h + BAR <= wh) { ww = img.w < 420 ? 420 : img.w; wh = img.h + BAR < 160 ? 160 : img.h + BAR; }
    char title[96];
    snprintf(title, sizeof title, "Resim");
    win = win_create(ww, wh, title);
    if (win < 0 || !cv_init(&cv, ww, wh)) { eprintf("Pencere açılamadı\n"); return 1; }
    for (;;) {
        draw();
        struct win_event ev;
        if (!win_event(win, &ev, 1000)) continue;
        if (ev.type == EV_CLOSE) return 0;
        if (ev.type != EV_KEY) continue;
        uint32_t k = (uint32_t)ev.a;
        int z = zoom ? zoom : fit_zoom();
        if (k == 27 || k == 17) return 0;
        else if (k == '+' || k == '=') zoom = z * 3 / 2 > 800 ? 800 : z * 3 / 2;
        else if (k == '-') zoom = z * 2 / 3 < 5 ? 5 : z * 2 / 3;
        else if (k == '0') zoom = 0;
        else if (k == '1') zoom = 100;
        else if (k == TUS_SOL) panx -= ww / 4;
        else if (k == TUS_SAG) panx += ww / 4;
        else if (k == TUS_YUKARI) pany -= wh / 4;
        else if (k == TUS_ASAGI) pany += wh / 4;
        else if (k == TUS_SAYFA_ASAGI || k == TUS_SAYFA_YUKARI || k == ' ') {
            char next[192];
            if (neighbor(k == TUS_SAYFA_YUKARI ? -1 : 1, next, sizeof next)) {
                struct anka_image old = img;
                char oldp[192];
                snprintf(oldp, sizeof oldp, "%s", path);
                open_path(next);
                if (load(path, &img)) { free(old.px); zoom = 0; panx = pany = 0; }
                else { img = old; snprintf(path, sizeof path, "%s", oldp); }
            }
        }
    }
}
