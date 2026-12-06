// kabuk: AnkaOS'un kullanıcı modunda (ring 3) çalışan komut satırı.
//
// Kernel'e sadece sistem çağrılarıyla erişir. Dosya komutları burada yazılı; programları
// ön planda ya da arka planda (&) başlatır. Kernel'e özgü komutları (mark, disk, demo, open...)
// kcmd sistem çağrısıyla kernel'e iletir. Dosyaların görevleri: kabuk.h
#include "kabuk.h"

char line[LINE_MAX + 1];
size_t line_len;
char *history[HIST_MAX];
int hist_count;

struct job jobs[MAX_JOBS];
int job_serial;

void color(uint32_t c) { set_color(c); }

int last_status;             // son komutun çıkış kodu ($?); && ve || buna bakar
bool exit_requested;         // exit komutu: betik/kabuk biter
bool aborted;                // Ctrl+C ile kesildi: döngü ve betik durur
char **posv;                 // konumsal argümanlar: $0 $1 ... (betik ya da -c)
int posc;
long last_bg_pid;
bool interactive;
bool errexit, xtrace;
int cond_depth;
char *traps[TRAP_N];

// Tuzak komutunu çalıştırır; $? korunur (tuzak exit N demedikçe), tuzak içinde tuzak çalışmaz
void run_trap(int which) {
    static bool in_trap;
    if (in_trap || !traps[which] || !*traps[which]) return;
    in_trap = true;
    char *cmd = malloc(strlen(traps[which]) + 1);
    if (cmd) {
        strcpy(cmd, traps[which]);
        int saved = last_status;
        bool was_exit = exit_requested, was_abort = aborted;
        exit_requested = false;
        aborted = false;
        int saved_cond = cond_depth;
        cond_depth = 0;
        run_text(cmd);
        cond_depth = saved_cond;
        if (!exit_requested) last_status = saved;
        exit_requested = exit_requested || was_exit;
        aborted = aborted || was_abort;
        free(cmd);
    }
    in_trap = false;
}

static const char *const trap_names[TRAP_N] = { "EXIT", "ERR", "INT" };

static int trap_index(const char *s) {
    if (!strncmp(s, "SIG", 3)) s += 3;
    if (!strcmp(s, "EXIT") || !strcmp(s, "0")) return TRAP_EXIT;
    if (!strcmp(s, "ERR")) return TRAP_ERR;
    if (!strcmp(s, "INT") || !strcmp(s, "2")) return TRAP_INT;
    return -1;
}

// trap                 tuzakları listele
// trap 'komut' AD...   AD: EXIT (kabuk/betik biterken), ERR (komut başarısız olunca), INT (Ctrl+C ile kesilince)
// trap - AD...         tuzağı kaldır
int cmd_trap(int argc, char **argv) {
    if (argc == 1) {
        for (int i = 0; i < TRAP_N; i++) if (traps[i]) printf("trap '%s' %s\n", traps[i], trap_names[i]);
        return 0;
    }
    if (argc < 3) { eprintf("Kullanım: trap 'komut' EXIT|ERR|INT, trap - EXIT\n"); return 2; }
    int status = 0;
    for (int i = 2; i < argc; i++) {
        int t = trap_index(argv[i]);
        if (t < 0) { eprintf("trap: %s: bilinmeyen sinyal (EXIT, ERR, INT)\n", argv[i]); status = 1; continue; }
        free(traps[t]);
        traps[t] = NULL;
        if (strcmp(argv[1], "-")) {
            traps[t] = malloc(strlen(argv[1]) + 1);
            if (traps[t]) strcpy(traps[t], argv[1]);
        }
    }
    return status;
}

// Betik/satır bittikten sonra: Ctrl+C ile kesildiyse INT tuzağı
static void after_run(void) {
    if (aborted && traps[TRAP_INT]) run_trap(TRAP_INT);
}

static int finish(void) {
    run_trap(TRAP_EXIT);
    return last_status;
}

void error(const char *cmd, const char *what, long err) {
    last_status = 1;
    color(RENK_KIRMIZI);
    eprintf("%s: %s: %s\n", cmd, what, strerror(err));     // standart hata: 2> ile yönlendirilebilir
    color(RENK_NORMAL);
}

// ---- çok satırlı giriş ---------------------------------------------------------------
// Satır yarım kaldıysa (kapanmamış tırnak, sonda \\ | && ||, açık if/for/while/case/{) "> " istemiyle
// devamı okunur. Çalışan metin gerçek satır sonlarını içerir; geçmişe tek satırlık hâli yazılır
// ("; " ile birleştirilir, yorumlar atılır; tırnak içinde satır sonu varsa geçmişe yazılmaz).
static char text[4096];                 // çalıştırılacak metin (line çalışırken değişebilir)
static size_t text_len;
static char hist[LINE_MAX + 1];
static size_t hist_len;
static bool hist_ok;

// 0: tamam, 1: açık tırnak, 2: tırnak dışında sonda '\\'
static int open_quote(const char *s) {
    char q = 0;
    for (const char *p = s; *p; p++) {
        if (q == '\'') { if (*p == '\'') q = 0; continue; }
        if (q == '"') { if (*p == '\\' && p[1]) p++; else if (*p == '"') q = 0; continue; }
        if (*p == '\\') { if (!p[1]) return 2; p++; continue; }
        if (*p == '\'' || *p == '"') { q = *p; continue; }
        if (*p == '#' && (p == s || p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n' || p[-1] == ';'))
            while (p[1] && p[1] != '\n') p++;
    }
    return q ? 1 : 0;
}

// Satırın yorumsuz, sondaki boşlukları atılmış uzunluğu (geçmiş ve satır sonu işleci için)
static size_t code_len(const char *s, size_t n) {
    char q = 0;
    size_t i = 0;
    for (; i < n; i++) {
        char c = s[i];
        if (q == '\'') { if (c == '\'') q = 0; continue; }
        if (q == '"') { if (c == '\\' && i + 1 < n) i++; else if (c == '"') q = 0; continue; }
        if (c == '\\') { i++; continue; }
        if (c == '\'' || c == '"') { q = c; continue; }
        if (c == '#' && (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t' || s[i - 1] == ';')) break;
    }
    if (i > n) i = n;
    while (i && (s[i - 1] == ' ' || s[i - 1] == '\t')) i--;
    return i;
}

static bool ends_with(const char *s, size_t n, const char *suffix) {
    size_t l = strlen(suffix);
    return n >= l && !memcmp(s + n - l, suffix, l);
}

static bool ends_with_op(const char *s, size_t n) {
    return ends_with(s, n, "|") || ends_with(s, n, "&&");                // "||" de '|' ile biter
}

// Sonda anahtar kelime (do, then, else, {, in): ardından ';' gerekmez
static bool ends_kw(const char *s, size_t n, const char *kw) {
    size_t l = strlen(kw);
    return ends_with(s, n, kw) && (n == l || s[n - l - 1] == ' ' || s[n - l - 1] == '\t' || s[n - l - 1] == ';');
}

static void hist_append(const char *s, size_t n, const char *sep) {
    while (n && (*s == ' ' || *s == '\t')) { s++; n--; }
    size_t l = strlen(sep);
    if (!n) return;
    if (hist_len + l + n > LINE_MAX) { hist_ok = false; return; }
    if (hist_len) { memcpy(hist + hist_len, sep, l); hist_len += l; }
    memcpy(hist + hist_len, s, n);
    hist_len += n;
    hist[hist_len] = '\0';
}

// line'daki ilk satırdan başlayarak tamamlanmış metni text'e toplar; false: Ctrl+C ile vazgeçildi
static bool read_more(void) {
    memcpy(text, line, line_len + 1);
    text_len = line_len;
    hist_len = 0;
    hist_ok = true;
    bool multi = false;
    size_t line_start = 0;                                               // son satırın text içindeki başı
    hist_append(line, code_len(line, line_len), "");
    for (;;) {
        // << belgeleri: gövde satırları sonlandırıcıya kadar aynen okunur; tırnak ve blok
        // denetimi gövdeleri <<< "..." hâline getirilmiş metne bakar
        int hd_open = 0;
        char *f = heredoc_fold(text, &hd_open);
        const char *chk = f ? f : text;
        if (f && strcmp(f, text)) hist_ok = false;                    // çok satırlı belge geçmişe tek satır olamaz
        int oq = hd_open ? 0 : open_quote(chk);
        size_t cl = line_start + code_len(text + line_start, text_len - line_start);
        bool op = !hd_open && !oq && ends_with_op(text, cl);
        bool more = hd_open || oq || op || open_blocks(chk);
        free(f);
        if (!more) break;
        multi = true;
        const char *sep;
        if (hd_open) { text[text_len++] = '\n'; sep = "; "; }
        else if (oq == 2) { text_len--; sep = ""; }                    // \\ + Enter: satır birleşir
        else {
            // | && || sonrası: aynı komutun devamı (satır sonu ifade ayırırdı; yorum atılır)
            if (op) { text_len = cl; text[text_len++] = ' '; }
            else text[text_len++] = '\n';
            if (oq == 1) hist_ok = false;                                // tırnak içinde satır sonu
            const char *h = hist;
            size_t n = hist_len;
            sep = !n || ends_with(h, n, ";") || ends_with_op(h, n) || ends_kw(h, n, "do") || ends_kw(h, n, "then")
                  || ends_kw(h, n, "else") || ends_kw(h, n, "{") || ends_kw(h, n, "in") ? " " : "; ";
        }
        line_start = text_len;
        text[text_len] = '\0';
        color(RENK_SOLUK); printf("> "); color(RENK_NORMAL);
        if (!read_line()) return false;
        if (text_len + line_len + 1 >= sizeof text) {
            color(RENK_KIRMIZI); eprintf("kabuk: komut çok uzun (en fazla %u bayt)\n", (unsigned)sizeof text - 1); color(RENK_NORMAL);
            return false;
        }
        memcpy(text + text_len, line, line_len + 1);
        text_len += line_len;
        size_t c = code_len(line, line_len);
        if (oq == 2 && hist_len && hist[hist_len - 1] == '\\') hist[--hist_len] = '\0';
        hist_append(line, c, sep);
    }
    if (!multi) add_history();
    else if (hist_ok && hist_len) add_history_text(hist, hist_len);
    return true;
}

int main(int argc, char **argv) {
    anka_ignore_epipe = true;   // borunun okuyanı kalsa da kabuk çalışmaya devam etmeli
    if (!getenv("EV")) var_assign("EV", "/ev", true);   // ev dizini (~); programlar da görür
    posv = argv;
    posc = argc;
    // Betik ya da -c: etkileşimsiz
    if (argc >= 3 && !strcmp(argv[1], "-c")) {
        static char *pv[MAX_ARGS + 2];
        pv[0] = "kabuk";
        posc = 1;
        for (int i = 3; i < argc && posc < MAX_ARGS + 1; i++) pv[posc++] = argv[i];
        posv = pv;
        run_text(argv[2]);
        after_run();
        return finish();
    }
    if (argc >= 2) {
        posv = argv + 1;                                // $0 betiğin yolu
        posc = argc - 1;
        run_file(argv[1]);
        after_run();
        return finish();
    }

    interactive = true;
    load_history();
    color(RENK_TURUNCU); printf("kabuk");
    color(RENK_NORMAL);  printf(": AnkaOS'un kullanıcı modunda (ring 3) çalışan kabuğu. Görev #%ld.\n", getpid());
    printf("Komutlar için "); color(RENK_TURUNCU); printf("help"); color(RENK_NORMAL);
    printf(", Mark ile konuşmak için "); color(RENK_MAVI); printf("mark"); color(RENK_NORMAL); printf(" yaz.\n\n");
    struct anka_stat rc;
    if (stat("/ev/.kabukrc", &rc) == 0) { run_file("/ev/.kabukrc"); exit_requested = false; aborted = false; }

    for (;;) {
        check_jobs();
        prompt();
        if (!read_line()) { last_status = 130; continue; }
        if (!read_more()) { last_status = 130; continue; }
        aborted = false;
        run_text(text);
        after_run();
        if (exit_requested) break;
    }
    finish();
    printf("Güle güle!\n");
    return last_status;
}

