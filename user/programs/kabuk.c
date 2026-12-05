// kabuk: AnkaOS'un kullanıcı modunda (ring 3) çalışan komut satırı.
//
// Kernel'e sadece sistem çağrılarıyla erişir. Dosya komutları burada yazılı; programları
// ön planda ya da arka planda (&) başlatır. Kernel'e özgü komutları (mark, disk, demo, open...)
// kcmd sistem çağrısıyla kernel'e iletir.
#include "anka.h"

#define LINE_MAX  600       // bayt (UTF-8)
#define HIST_MAX  32
#define MAX_ARGS  16
#define MAX_JOBS  8

#define RENK_YOL  0x7FD1AE

static char line[LINE_MAX + 1];
static size_t line_len;
static char *history[HIST_MAX];
static int hist_count;

struct job { long pid; int num; char name[32]; bool used; };
static struct job jobs[MAX_JOBS];
static int job_serial;

static void color(uint32_t c) { set_color(c); }

static int last_status;             // son komutun çıkış kodu ($?); && ve || buna bakar
static bool exit_requested;         // exit komutu: betik/kabuk biter
static bool aborted;                // Ctrl+C ile kesildi: döngü ve betik durur
static char **posv;                 // konumsal argümanlar: $0 $1 ... (betik ya da -c)
static int posc;

static void error(const char *cmd, const char *what, long err) {
    last_status = 1;
    color(RENK_KIRMIZI);
    eprintf("%s: %s: %s\n", cmd, what, strerror(err));     // standart hata: 2> ile yönlendirilebilir
    color(RENK_NORMAL);
}

// ---- satır okuma ---------------------------------------------------------------

static void prompt(void) {
    char cwd[256];
    getcwd(cwd, sizeof cwd);
    color(RENK_TURUNCU); printf("anka");
    color(RENK_SOLUK);   printf(":");
    color(RENK_YOL);     printf("%s", cwd);
    color(RENK_SOLUK);   printf("> ");
    color(RENK_NORMAL);
}

// Satır düzenleme: imleç (line_pos, bayt) satırın herhangi bir yerinde olabilir. Ekran imleci
// ESC [ n D ile silmeden sola taşınır; sağa gitmek için alttaki karakter yeniden yazılır.
static size_t line_pos;

static void cursor_back(size_t chars) {
    if (!chars) return;
    char b[16];
    int n = snprintf(b, sizeof b, "\x1b[%luD", (unsigned long)chars);
    write(b, (size_t)n);
}

static size_t prev_char(size_t i) {
    do i--; while (i > 0 && ((unsigned char)line[i] & 0xC0) == 0x80);
    return i;
}
static size_t next_char(size_t i) {
    do i++; while (i < line_len && ((unsigned char)line[i] & 0xC0) == 0x80);
    return i;
}

// İmleçten sonrasını yeniden yazar (extra: silinen karakterler için sona boşluk), imleci geri getirir
static void redraw_tail(size_t extra) {
    write(line + line_pos, line_len - line_pos);
    for (size_t i = 0; i < extra; i++) write(" ", 1);
    cursor_back(utf8_len(line + line_pos) + extra);
}

static void move_end(void) {
    write(line + line_pos, line_len - line_pos);
    line_pos = line_len;
}

static void erase_line(void) {
    move_end();
    for (size_t n = utf8_len(line); n > 0; n--) write("\b", 1);
}

static void set_line(const char *s) {
    erase_line();
    line_len = strlen(s);
    if (line_len > LINE_MAX) line_len = LINE_MAX;
    memcpy(line, s, line_len);
    line[line_len] = '\0';
    write(line, line_len);
    line_pos = line_len;
}

// İmlecin olduğu yere ekler
static bool insert_text(const char *s, size_t n) {
    if (line_len + n > LINE_MAX) return false;
    memmove(line + line_pos + n, line + line_pos, line_len - line_pos + 1);
    memcpy(line + line_pos, s, n);
    line_len += n;
    write(s, n);
    line_pos += n;
    if (line_pos < line_len) redraw_tail(0);
    return true;
}

// [from, to) baytlarını siler; imleç from'da olmalı
static void delete_range(size_t from, size_t to) {
    size_t chars = 0;
    for (size_t i = from; i < to; i = next_char(i)) chars++;
    memmove(line + from, line + to, line_len - to + 1);
    line_len -= to - from;
    redraw_tail(chars);
}

static void complete(void);         // Tab tamamlama (aşağıda)

// false: Ctrl+C ile iptal
static bool read_line(void) {
    line_len = line_pos = 0;
    line[0] = '\0';
    int hpos = hist_count;
    for (;;) {
        uint32_t k = read_key();
        if (k == '\n') { move_end(); write("\n", 1); return true; }
        // Ctrl+C: kernel bayrağını da tüket, yoksa sonraki komut başlar başlamaz kesilir
        if (k == 3) { ctrl_c_pressed(); move_end(); printf("^C\n"); line_len = line_pos = 0; line[0] = '\0'; return false; }
        if (k == '\b') {
            if (line_pos == 0) continue;
            size_t p = prev_char(line_pos);
            cursor_back(1);
            line_pos = p;
            delete_range(p, next_char(p));
        } else if (k == TUS_SIL || k == 4) {         // Delete, Ctrl+D
            if (line_pos < line_len) delete_range(line_pos, next_char(line_pos));
        } else if (k == TUS_SOL || k == 2) {         // Ctrl+B
            if (line_pos > 0) { line_pos = prev_char(line_pos); cursor_back(1); }
        } else if (k == TUS_SAG || k == 6) {         // Ctrl+F
            if (line_pos < line_len) { size_t n = next_char(line_pos); write(line + line_pos, n - line_pos); line_pos = n; }
        } else if (k == TUS_BAS || k == 1) {         // Home, Ctrl+A
            size_t c = 0;
            for (size_t i = 0; i < line_pos; i = next_char(i)) c++;
            cursor_back(c);
            line_pos = 0;
        } else if (k == TUS_SON || k == 5) {         // End, Ctrl+E
            move_end();
        } else if (k == 11) {                        // Ctrl+K: imleçten sona kadar sil
            if (line_pos < line_len) delete_range(line_pos, line_len);
        } else if (k == 21) {                        // Ctrl+U: başından imlece kadar sil
            if (line_pos > 0) {
                size_t to = line_pos, c = 0;
                for (size_t i = 0; i < to; i = next_char(i)) c++;
                cursor_back(c);
                line_pos = 0;
                delete_range(0, to);
            }
        } else if (k == '\t') {
            complete();
        } else if (k == 12) {                       // Ctrl+L
            char *a[] = { "clear" };
            kcmd(a, 1);
            prompt();
            write(line, line_len);
            cursor_back(utf8_len(line + line_pos));
        } else if (k == TUS_YUKARI) {
            if (hpos > 0) set_line(history[--hpos]);
        } else if (k == TUS_ASAGI) {
            if (hpos < hist_count - 1) set_line(history[++hpos]);
            else if (hpos == hist_count - 1) { hpos = hist_count; set_line(""); }
        } else if (k >= 32 && k < 0xE000 && k != 127) {
            char enc[4];
            int n = utf8_encode(k, enc);
            insert_text(enc, (size_t)n);
        }
    }
}

static void add_history(void) {
    if (line_len == 0) return;
    if (hist_count > 0 && !strcmp(history[hist_count - 1], line)) return;
    if (hist_count == HIST_MAX) {
        free(history[0]);
        for (int i = 1; i < HIST_MAX; i++) history[i - 1] = history[i];
        hist_count--;
    }
    char *copy = malloc(line_len + 1);
    if (!copy) return;
    memcpy(copy, line, line_len + 1);
    history[hist_count++] = copy;
}

// Komut satırını parçalar. Kurallar (sh'ye benzer):
//   boşluk ayırır; 'tek tırnak' içi olduğu gibi; "çift tırnak" içinde \" ve \\ kaçışları;
//   tırnak dışında \x tek karakteri korur; tırnaklar kelimenin ortasında da olabilir (a"b c"d -> ab cd).
// Tırnak dışındaki | > >> 2> 2>> 2>&1 ve en sondaki & işleç olur (sabit işaretçiler: tırnaklı ">" metindir).
static char op_pipe[] = "|", op_out[] = ">", op_app[] = ">>", op_bg[] = "&";
static char op_err[] = "2>", op_err_app[] = "2>>", op_err_out[] = "2>&1";
static char tokbuf[4096];
static const char *tok_error;

// ---- kabuk değişkenleri: AD=değer, $AD, ${AD}, $? (son çıkış kodu), $$ (kabuğun görev no'su), ~ -> $EV
#define MAX_VARS 48
static struct { char name[32]; char *value; } vars[MAX_VARS];
static int nvars;

static bool var_char(char c, bool first) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || (!first && c >= '0' && c <= '9');
}

static const char *var_get(const char *name) {
    for (int i = 0; i < nvars; i++) if (!strcmp(vars[i].name, name)) return vars[i].value;
    return getenv(name);            // kabuğu başlatandan gelen ortam
}

static bool var_set(const char *name, const char *value) {
    if (strlen(name) >= sizeof vars[0].name) return false;
    char *v = malloc(strlen(value) + 1);
    if (!v) return false;
    strcpy(v, value);
    for (int i = 0; i < nvars; i++)
        if (!strcmp(vars[i].name, name)) { free(vars[i].value); vars[i].value = v; return true; }
    if (nvars == MAX_VARS) { free(v); return false; }
    strcpy(vars[nvars].name, name);
    vars[nvars++].value = v;
    return true;
}

static void var_unset(const char *name) {
    unsetenv(name);
    for (int i = 0; i < nvars; i++)
        if (!strcmp(vars[i].name, name)) { free(vars[i].value); vars[i] = vars[--nvars]; return; }
}

// AD=değer: kabuk değişkeni; ad ortamdaysa (export edilmişse) ortam da güncellenir
static bool var_assign(const char *name, const char *value, bool export) {
    if (!var_set(name, value)) return false;
    if (export || getenv(name)) setenv(name, value);
    return true;
}

// "AD=değer" mi? (ad geçerli bir değişken adı olmalı)
static bool is_assignment(const char *t) {
    if (!var_char(*t, true)) return false;
    while (var_char(*t, false)) t++;
    return *t == '=';
}

// ---- $(( )) aritmetiği: tamsayı; + - * / % ( ), karşılaştırma (< <= > >= == !=, 1/0), değişken adları
static const char *ap;
static bool aerr;
static long a_cmp(void);
static void a_ws(void) { while (*ap == ' ' || *ap == '\t') ap++; }
static long a_prim(void) {
    a_ws();
    if (*ap == '(') { ap++; long v = a_cmp(); a_ws(); if (*ap == ')') ap++; else aerr = true; return v; }
    if (*ap == '-') { ap++; return -a_prim(); }
    if (*ap == '+') { ap++; return a_prim(); }
    if (*ap == '!') { ap++; return !a_prim(); }
    if (*ap >= '0' && *ap <= '9') { long v = 0; while (*ap >= '0' && *ap <= '9') v = v * 10 + (*ap++ - '0'); return v; }
    if (*ap == '$') ap++;
    if (var_char(*ap, true)) {
        char name[32];
        size_t n = 0;
        while (var_char(*ap, n == 0)) { if (n < sizeof name - 1) name[n++] = *ap; ap++; }
        name[n] = '\0';
        const char *v = var_get(name);
        return v ? atoi(v) : 0;
    }
    aerr = true;
    return 0;
}
static long a_mul(void) {
    long v = a_prim();
    for (;;) {
        a_ws();
        char op = *ap;
        if (op != '*' && op != '/' && op != '%') return v;
        ap++;
        long r = a_prim();
        if (op == '*') v *= r;
        else if (r == 0) { aerr = true; return 0; }
        else v = op == '/' ? v / r : v % r;
    }
}
static long a_add(void) {
    long v = a_mul();
    for (;;) {
        a_ws();
        if (*ap == '+') { ap++; v += a_mul(); }
        else if (*ap == '-') { ap++; v -= a_mul(); }
        else return v;
    }
}
static long a_cmp(void) {
    long v = a_add();
    for (;;) {
        a_ws();
        if (ap[0] == '<' && ap[1] == '=') { ap += 2; v = v <= a_add(); }
        else if (ap[0] == '>' && ap[1] == '=') { ap += 2; v = v >= a_add(); }
        else if (ap[0] == '=' && ap[1] == '=') { ap += 2; v = v == a_add(); }
        else if (ap[0] == '!' && ap[1] == '=') { ap += 2; v = v != a_add(); }
        else if (*ap == '<') { ap++; v = v < a_add(); }
        else if (*ap == '>') { ap++; v = v > a_add(); }
        else return v;
    }
}
static bool arith(const char *e, long *out) {
    ap = e;
    aerr = false;
    *out = a_cmp();
    a_ws();
    return !aerr && !*ap;
}

// s '$' konumunda: değişkeni açıp tokbuf'a yazar; işlenen kaynak uzunluğunu döner (0: '$' düz metin)
static size_t expand_var(const char *s, size_t *w) {
    char name[32], num[24];
    const char *val = NULL;
    size_t used;
    static char joined[1024];
    if (s[1] == '(' && s[2] == '(') {                // $(( aritmetik ))
        int depth = 0;
        size_t i = 3;
        for (; s[i]; i++) {
            if (s[i] == '(') depth++;
            else if (s[i] == ')') { if (depth == 0 && s[i + 1] == ')') break; depth--; }
        }
        if (!s[i]) { tok_error = "kapanmamış $(( ))"; return 1; }
        static char expr[256];
        size_t el = i - 3 < sizeof expr - 1 ? i - 3 : sizeof expr - 1;
        memcpy(expr, s + 3, el);
        expr[el] = '\0';
        long v;
        if (!arith(expr, &v)) { tok_error = "aritmetik hatası ($(( )) içinde)"; return 1; }
        snprintf(num, sizeof num, "%ld", v);
        val = num;
        used = i + 2;
    }
    else if (s[1] >= '0' && s[1] <= '9') { val = s[1] - '0' < posc ? posv[s[1] - '0'] : ""; used = 2; }
    else if (s[1] == '#') { snprintf(num, sizeof num, "%d", posc > 0 ? posc - 1 : 0); val = num; used = 2; }
    else if (s[1] == '@' || s[1] == '*') {
        size_t n = 0;
        joined[0] = '\0';
        for (int i = 1; i < posc; i++) n += (size_t)snprintf(joined + n, n < sizeof joined ? sizeof joined - n : 0, "%s%s", i > 1 ? " " : "", posv[i]);
        val = joined;
        used = 2;
    }
    else if (s[1] == '?') { snprintf(num, sizeof num, "%d", last_status); val = num; used = 2; }
    else if (s[1] == '$') { snprintf(num, sizeof num, "%ld", getpid()); val = num; used = 2; }
    else if (s[1] == '{') {
        size_t n = 0;
        while (var_char(s[2 + n], n == 0) && n < sizeof name - 1) { name[n] = s[2 + n]; n++; }
        if (!n || s[2 + n] != '}') return 0;
        name[n] = '\0';
        used = n + 3;
    } else if (var_char(s[1], true)) {
        size_t n = 0;
        while (var_char(s[1 + n], n == 0) && n < sizeof name - 1) { name[n] = s[1 + n]; n++; }
        name[n] = '\0';
        used = n + 1;
    } else {
        return 0;
    }
    if (!val) {
        static char cwd[256];
        if (!strcmp(name, "PWD")) { getcwd(cwd, sizeof cwd); val = cwd; }
        else val = var_get(name);
    }
    if (val) {
        size_t l = strlen(val);
        if (*w + l + 8 >= sizeof tokbuf) { tok_error = "satır çok uzun"; return used; }
        memcpy(tokbuf + *w, val, l);
        *w += l;
    }
    return used;
}

static bool is_op(const char *t) {
    return t == op_pipe || t == op_out || t == op_app || t == op_bg || t == op_err || t == op_err_app || t == op_err_out;
}

static bool word_end(const char *s) {
    return !*s || *s == ' ' || *s == '\t' || *s == '|' || *s == '>' || *s == ';' ||
           (*s == '&' && (s[1] == ' ' || !s[1] || s[1] == '&'));
}

static void run_text(const char *text);
static bool program_path(const char *name, char *path, size_t size);

// "$(" konumundan eşleşen ')' konumu (tırnaklar ve iç içe parantezler gözetilir); yoksa 0
static size_t subst_end(const char *s) {
    int depth = 0;
    char q = 0;
    for (size_t i = 2; s[i]; i++) {
        char c = s[i];
        if (q == '\'') { if (c == '\'') q = 0; continue; }
        if (q == '"') { if (c == '\\' && s[i + 1]) i++; else if (c == '"') q = 0; continue; }
        if (c == '\'' || c == '"') { q = c; continue; }
        if (c == '\\' && s[i + 1]) { i++; continue; }
        if (c == '(') depth++;
        else if (c == ')') { if (!depth) return i; depth--; }
    }
    return 0;
}

// $(komut): komut bu kabukta (değişkenleri görerek), çıktısı boruya bağlı çalışır; borunun öbür ucunu
// 'yaz' geçici dosyaya yazar (büyük çıktıda kabuk kendi borusunu beklerken kilitlenmesin).
// Sondaki satır sonları atılır. Ayrıştırıcının tamponları iç komutta yeniden kullanıldığı için saklanır.
// Döner: işlenen kaynak uzunluğu.
static size_t cmd_subst(const char *s, size_t *w, char **argv, int argc) {
    size_t end = subst_end(s);
    if (!end) { tok_error = "kapanmamış $( )"; return 1; }
    size_t il = end - 2;
    char *inner = malloc(il + 1);
    char *save_buf = malloc(*w + 1);
    char **save_argv = malloc((size_t)(argc + 1) * sizeof *save_argv);
    static char out[3000];
    long on = 0;
    if (inner && save_buf && save_argv) {
        memcpy(inner, s + 2, il);
        inner[il] = '\0';
        memcpy(save_buf, tokbuf, *w);
        memcpy(save_argv, argv, (size_t)argc * sizeof *argv);
        static int seq;
        char tmp[64], yp[300];
        snprintf(tmp, sizeof tmp, "/tmp/.kabuk_%ld_%d", getpid(), seq++);
        int p[2];
        if (program_path("yaz", yp, sizeof yp) && pipe(p) == 0) {
            char *ea[3] = { "yaz", tmp, NULL };
            long ypid = spawn_io(yp, ea, 2, p[0], -1);
            close(p[0]);
            if (ypid > 0) {
                int prev = set_stdout(p[1]);
                bool was_exit = exit_requested;
                run_text(inner);
                exit_requested = was_exit;        // $( ) içindeki exit sadece onu bitirir
                set_stdout(prev);
                close(p[1]);
                wait_pid(ypid, true);
                on = file_read(tmp, out, sizeof out - 1);
                if (on < 0) on = 0;
                unlink(tmp, false);
            } else {
                close(p[1]);
            }
        }
        memcpy(tokbuf, save_buf, *w);
        memcpy(argv, save_argv, (size_t)argc * sizeof *argv);
    }
    free(inner);
    free(save_buf);
    free(save_argv);
    tok_error = NULL;
    while (on > 0 && (out[on - 1] == '\n' || out[on - 1] == '\r')) on--;
    if (*w + (size_t)on + 8 >= sizeof tokbuf) { tok_error = "satır çok uzun"; return end + 1; }
    memcpy(tokbuf + *w, out, (size_t)on);
    *w += (size_t)on;
    return end + 1;
}

// < 0: sözdizimi hatası (tok_error)
static int tokenize(const char *s, char **argv) {
    int argc = 0;
    size_t w = 0;
    tok_error = NULL;
    for (;;) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        if (argc >= MAX_ARGS * 4) { tok_error = "çok fazla kelime"; return -1; }
        if (*s == '|') { argv[argc++] = op_pipe; s++; continue; }
        if (*s == '>') { bool app = s[1] == '>'; argv[argc++] = app ? op_app : op_out; s += app ? 2 : 1; continue; }
        if (s[0] == '2' && s[1] == '>') {
            if (s[2] == '&' && s[3] == '1') { argv[argc++] = op_err_out; s += 4; }
            else if (s[2] == '>') { argv[argc++] = op_err_app; s += 3; }
            else { argv[argc++] = op_err; s += 2; }
            continue;
        }
        if (*s == '&' && (s[1] == ' ' || !s[1])) { argv[argc++] = op_bg; s++; continue; }
        argv[argc++] = tokbuf + w;
        size_t word_start = w;
        bool quoted = false;
        // ~ ya da ~/... : ev dizini
        if (*s == '~' && (word_end(s + 1) || s[1] == '/')) {
            const char *ev = var_get("EV");
            if (!ev) ev = "/ev";
            size_t l = strlen(ev);
            if (w + l + 8 >= sizeof tokbuf) { tok_error = "satır çok uzun"; return -1; }
            memcpy(tokbuf + w, ev, l);
            w += l;
            s++;
        }
        while (!word_end(s)) {
            if (w + 8 >= sizeof tokbuf) { tok_error = "satır çok uzun"; return -1; }
            size_t used, before = w;
            if (*s == '$' && ((s[1] == '(' && s[2] != '(') ? (used = cmd_subst(s, &w, argv, argc)) : (used = expand_var(s, &w)))) {
                if (tok_error) return -1;
                s += used;
                // Tırnaksız açılan değer boşluklardan kelimelere bölünür (sh gibi): for x in $LISTE.
                // Atamanın sağ tarafı bölünmez: n=$(komut)
                bool assign = false;
                if (before > word_start && var_char(tokbuf[word_start], true)) {
                    size_t k = word_start;
                    while (k < before && var_char(tokbuf[k], false)) k++;
                    assign = k < before && tokbuf[k] == '=';
                }
                if (assign) continue;
                static char piece[4096];
                size_t pl = w - before < sizeof piece ? w - before : sizeof piece;
                memcpy(piece, tokbuf + before, pl);
                w = before;
                for (size_t k = 0; k < pl; k++) {
                    char c = piece[k];
                    if (c != ' ' && c != '\t' && c != '\n') { tokbuf[w++] = c; continue; }
                    if (w == word_start && !quoted) continue;
                    if (argc >= MAX_ARGS * 4) { tok_error = "çok fazla kelime"; return -1; }
                    tokbuf[w++] = '\0';
                    argv[argc++] = tokbuf + w;
                    word_start = w;
                    quoted = false;
                }
            } else if (*s == '\'') {
                quoted = true;
                for (s++; *s && *s != '\''; ) tokbuf[w++] = *s++;
                if (!*s) { tok_error = "kapanmamış tek tırnak (')"; return -1; }
                s++;
            } else if (*s == '"') {
                quoted = true;
                for (s++; *s && *s != '"'; ) {
                    if (w + 8 >= sizeof tokbuf) { tok_error = "satır çok uzun"; return -1; }
                    if (*s == '$' && ((s[1] == '(' && s[2] != '(') ? (used = cmd_subst(s, &w, argv, argc)) : (used = expand_var(s, &w)))) {
                        if (tok_error) return -1;
                        s += used;
                        continue;
                    }
                    if (*s == '\\' && (s[1] == '"' || s[1] == '\\' || s[1] == '$')) s++;
                    tokbuf[w++] = *s++;
                }
                if (!*s) { tok_error = "kapanmamış çift tırnak (\")"; return -1; }
                s++;
            } else if (*s == '\\' && s[1]) {
                quoted = true;
                tokbuf[w++] = s[1];
                s += 2;
            } else {
                tokbuf[w++] = *s++;
            }
        }
        if (w == word_start && !quoted) { argc--; continue; }   // boş açılan $YOK kelime olmaz
        tokbuf[w++] = '\0';
    }
    return argc;
}

// ---- dosya komutları -------------------------------------------------------------

static void print_padded(const char *s, const char *suffix, size_t width) {
    printf("%s%s", s, suffix);
    for (size_t n = utf8_len(s) + utf8_len(suffix); n < width; n++) write(" ", 1);
}

static void print_mtime(uint64_t mtime) {
    struct anka_time t;
    unix_to_time(mtime, &t);
    color(RENK_SOLUK);
    printf("%02u.%02u %02u:%02u", t.day, t.month, t.hour, t.minute);
    color(RENK_NORMAL);
}

static void cmd_ls(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : ".";
    struct anka_stat st;
    long r = stat(path, &st);
    if (r < 0) { error("ls", path, r); return; }
    if (!st.type) {
        printf("  "); print_padded(path, "", 28); printf(" %8lu B  ", st.size); print_mtime(st.mtime); printf("\n");
        return;
    }
    struct anka_dirent *e = malloc(256 * sizeof *e);
    if (!e) return;
    long n = readdir(path, e, 256);
    for (long i = 0; i < n; i++) {
        printf("  ");
        if (e[i].type) {
            color(RENK_MAVI); print_padded(e[i].name, "/", 28); color(RENK_NORMAL);
            printf(" %8s    ", "dizin");
        } else {
            print_padded(e[i].name, "", 28);
            printf(" %8lu B  ", e[i].size);
        }
        print_mtime(e[i].mtime);
        printf("\n");
    }
    if (n == 0) { color(RENK_SOLUK); printf("  (boş)\n"); color(RENK_NORMAL); }
    free(e);
}

static void cmd_cat(int argc, char **argv) {
    if (argc < 2) { eprintf("Kullanım: cat dosya\n"); return; }
    for (int i = 1; i < argc; i++) {
        struct anka_stat st;
        long r = stat(argv[i], &st);
        if (r == 0 && st.type) r = E_DIZIN;
        if (r < 0) { error("cat", argv[i], r); continue; }
        char *buf = malloc(st.size + 1);
        if (!buf) { error("cat", argv[i], E_BELLEK); continue; }
        long n = file_read(argv[i], buf, st.size);
        if (n > 0) {
            write(buf, (size_t)n);
            if (buf[n - 1] != '\n') write("\n", 1);
        }
        free(buf);
    }
}

static void cmd_echo(int argc, char **argv) {
    int redir = -1;
    for (int i = 1; i < argc; i++)
        if (argv[i] == op_out || argv[i] == op_app) { redir = i; break; }
    int end = redir < 0 ? argc : redir;
    char out[LINE_MAX + 2];
    size_t n = 0;
    for (int i = 1; i < end; i++) {
        size_t l = strlen(argv[i]);
        memcpy(out + n, argv[i], l);
        n += l;
        if (i + 1 < end) out[n++] = ' ';
    }
    out[n++] = '\n';
    if (redir < 0) { write(out, n); return; }
    if (redir + 1 >= argc) { eprintf("Kullanım: echo metin > dosya\n"); return; }
    long r = file_write(argv[redir + 1], out, n, argv[redir] == op_app);
    if (r < 0) error("echo", argv[redir + 1], r);
}

static void cmd_cp(int argc, char **argv) {
    if (argc != 3) { eprintf("Kullanım: cp kaynak hedef\n"); return; }
    struct anka_stat st, dst;
    long r = stat(argv[1], &st);
    if (r == 0 && st.type) r = E_DIZIN;
    if (r < 0) { error("cp", argv[1], r); return; }
    char target[300];
    if (stat(argv[2], &dst) == 0 && dst.type) {     // hedef dizin: içine aynı adla
        const char *base = argv[1];
        for (const char *p = argv[1]; *p; p++) if (*p == '/' && p[1]) base = p + 1;
        snprintf(target, sizeof target, "%s/%s", argv[2], base);
    } else {
        snprintf(target, sizeof target, "%s", argv[2]);
    }
    char *buf = malloc(st.size + 1);
    if (!buf) { error("cp", argv[1], E_BELLEK); return; }
    long n = file_read(argv[1], buf, st.size);
    r = file_write(target, buf, n > 0 ? (size_t)n : 0, false);
    if (r < 0) error("cp", target, r);
    free(buf);
}

static void tree_walk(const char *path, char *prefix, size_t plen, int *dirs, int *files) {
    struct anka_dirent *e = malloc(128 * sizeof *e);
    if (!e) return;
    long n = readdir(path, e, 128);
    for (long i = 0; i < n; i++) {
        bool last = i == n - 1;
        color(RENK_SOLUK);
        printf("%s%s", prefix, last ? "`-- " : "|-- ");
        if (e[i].type) {
            color(RENK_MAVI); printf("%s/\n", e[i].name); color(RENK_NORMAL);
            (*dirs)++;
            if (plen + 4 < 120) {
                memcpy(prefix + plen, last ? "    " : "|   ", 5);
                char sub[300];
                snprintf(sub, sizeof sub, "%s/%s", path, e[i].name);
                tree_walk(sub, prefix, plen + 4, dirs, files);
                prefix[plen] = '\0';
            }
        } else {
            color(RENK_NORMAL); printf("%s", e[i].name);
            color(RENK_SOLUK); printf("  (%lu B)\n", e[i].size);
            color(RENK_NORMAL);
            (*files)++;
        }
    }
    free(e);
}

static void cmd_tree(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : ".";
    struct anka_stat st;
    long r = stat(path, &st);
    if (r == 0 && !st.type) r = E_DIZIN_DEGIL;
    if (r < 0) { error("tree", path, r); return; }
    char full[256];
    if (!strcmp(path, ".")) getcwd(full, sizeof full); else snprintf(full, sizeof full, "%s", path);
    color(RENK_MAVI); printf("%s\n", full); color(RENK_NORMAL);
    char prefix[128] = "";
    int dirs = 0, files = 0;
    tree_walk(path, prefix, 0, &dirs, &files);
    printf("%d dizin, %d dosya\n", dirs, files);
}

// ---- süreçler -------------------------------------------------------------------

static void cmd_ps(void) {
    static const char *states[] = { "hazır", "çalışıyor", "uyuyor", "bitti", "askıda" };
    struct anka_task t[48];
    long n = ps(t, 48);
    color(RENK_SOLUK);
    printf("  %-4s %-12s %-6s %-10s %10s\n", "ID", "AD", "MOD", "DURUM", "CPU (ms)");
    color(RENK_NORMAL);
    for (long i = 0; i < n; i++) {
        printf("  %-4lu %-12s %-6s ", t[i].id, t[i].name, t[i].is_user ? "ring3" : "kernel");
        print_padded(t[i].state < 5 ? states[t[i].state] : "?", "", 10);
        printf(" %10lu\n", t[i].cpu_ms);
    }
    printf("  %ld görev\n", n);
}

static void check_jobs(void) {
    for (int i = 0; i < MAX_JOBS; i++) {
        if (!jobs[i].used) continue;
        long code = wait_pid(jobs[i].pid, false);
        if (code == E_CALISIYOR) continue;
        color(RENK_SOLUK);
        printf("[iş %d] bitti: %s (#%ld, çıkış kodu %ld)\n", jobs[i].num, jobs[i].name, jobs[i].pid, code);
        color(RENK_NORMAL);
        jobs[i].used = false;
    }
}

static void cmd_jobs(void) {
    int n = 0;
    for (int i = 0; i < MAX_JOBS; i++) {
        if (!jobs[i].used) continue;
        printf("  [iş %d] #%ld  %s\n", jobs[i].num, jobs[i].pid, jobs[i].name);
        n++;
    }
    if (!n) printf("  arka planda iş yok\n");
}

static bool program_path(const char *name, char *path, size_t size);

static int run_file(const char *path);

// test / [ ... ]: 0 doğru, 1 yanlış, 2 kullanım hatası
static int cmd_test(int argc, char **argv) {
    if (!strcmp(argv[0], "[")) {
        if (strcmp(argv[argc - 1], "]")) { eprintf("[: kapanış ']' eksik\n"); return 2; }
        argc--;
    }
    char **a = argv + 1;
    int n = argc - 1;
    bool neg = false;
    if (n > 0 && !strcmp(a[0], "!")) { neg = true; a++; n--; }
    bool r;
    struct anka_stat st;
    if (n == 0) r = false;
    else if (n == 1) r = a[0][0] != '\0';
    else if (n == 2) {
        if (!strcmp(a[0], "-z")) r = !a[1][0];
        else if (!strcmp(a[0], "-n")) r = a[1][0] != '\0';
        else if (!strcmp(a[0], "-e")) r = stat(a[1], &st) == 0;
        else if (!strcmp(a[0], "-f")) r = stat(a[1], &st) == 0 && !st.type;
        else if (!strcmp(a[0], "-d")) r = stat(a[1], &st) == 0 && st.type;
        else { eprintf("test: bilinmeyen işleç: %s\n", a[0]); return 2; }
    } else if (n == 3) {
        const char *op = a[1];
        long x = atoi(a[0]), y = atoi(a[2]);
        if (!strcmp(op, "=") || !strcmp(op, "==")) r = !strcmp(a[0], a[2]);
        else if (!strcmp(op, "!=")) r = strcmp(a[0], a[2]) != 0;
        else if (!strcmp(op, "-eq")) r = x == y;
        else if (!strcmp(op, "-ne")) r = x != y;
        else if (!strcmp(op, "-lt")) r = x < y;
        else if (!strcmp(op, "-le")) r = x <= y;
        else if (!strcmp(op, "-gt")) r = x > y;
        else if (!strcmp(op, "-ge")) r = x >= y;
        else { eprintf("test: bilinmeyen işleç: %s\n", op); return 2; }
    } else { eprintf("test: çok fazla argüman\n"); return 2; }
    return r != neg ? 0 : 1;
}

// ELF değilse (betik) /bin/kabuk ile çalıştırılır: kabuk <dosya> <argümanlar>. out en az argc+1 yer.
static int exec_argv(const char *path, char **argv, int argc, char **out, const char **exec_path) {
    char h[4];
    long n = file_read(path, h, 4);
    if (n == 4 && !memcmp(h, "\x7f" "ELF", 4)) {
        for (int i = 0; i < argc; i++) out[i] = argv[i];
        *exec_path = path;
        return argc;
    }
    out[0] = "kabuk";
    out[1] = (char *)path;
    if (argc > MAX_ARGS) argc = MAX_ARGS;
    for (int i = 1; i < argc; i++) out[i + 1] = argv[i];
    *exec_path = "/bin/kabuk";
    return argc + 1;
}

// /bin/<ad>, /programlar/<ad> (kur ile kurulanlar) ya da yol: programı başlat
static bool run_program(int argc, char **argv, bool background) {
    char path[300];
    if (!program_path(argv[0], path, sizeof path)) return false;

    char *xargv[MAX_ARGS + 2];
    const char *xpath;
    int xargc = exec_argv(path, argv, argc, xargv, &xpath);
    long pid = spawn(xpath, xargv, xargc);
    if (pid < 0) { error(argv[0], "başlatılamadı", pid); last_status = 126; return true; }
    last_status = 0;
    if (background) {
        int slot = -1;
        for (int i = 0; i < MAX_JOBS; i++) if (!jobs[i].used) { slot = i; break; }
        if (slot < 0) { printf("Çok fazla arka plan işi; bu iş beklenmeden çalışacak\n"); return true; }
        jobs[slot] = (struct job){ pid, ++job_serial, "", true };
        snprintf(jobs[slot].name, sizeof jobs[slot].name, "%s", argv[0]);
        color(RENK_SOLUK); printf("[iş %d] #%ld arka planda\n", job_serial, pid); color(RENK_NORMAL);
        return true;
    }
    long code = wait_pid(pid, true);
    last_status = (int)code;
    if (code == 130) { printf("^C\n"); aborted = true; }
    if (code != 0 && code != 130) {
        color(RENK_SOLUK); eprintf("[%s çıkış kodu %ld]\n", argv[0], code); color(RENK_NORMAL);
    }
    return true;
}

// ---- yardım --------------------------------------------------------------------

static const char *builtins[][2] = {
    { "help",    "bu yardım" },
    { "ls",      "dizin içeriği: ls [yol]" },
    { "cd",      "dizin değiştir: cd [yol]" },
    { "pwd",     "bulunduğun dizin" },
    { "cat",     "dosya içeriği" },
    { "tree",    "dizin ağacı" },
    { "echo",    "yaz: echo metin [> dosya | >> dosya]" },
    { "mkdir",   "dizin oluştur: mkdir [-p] yol" },
    { "touch",   "boş dosya" },
    { "cp",      "kopyala: cp kaynak hedef" },
    { "rm",      "sil: rm [-r] yol" },
    { "ps",      "görevler" },
    { "kill",    "görevi durdur: kill <id>" },
    { "jobs",    "arka plan işleri (program & ile başlatılır)" },
    { "|  >  >>", "boru ve yönlendirme: ls /bin | bul a > liste.txt" },
    { "2>  2>&1", "hata çıktısı: cat yok 2> hata.txt, komut > log 2>&1" },
    { "\"..\" '..'", "tırnak: cat \"/ev/a (2)/not.txt\" (boşluklu adlar)" },
    { "Tab",     "tamamla: komut ve dosya adları (iki seçenek varsa listeler)" },
    { "Oklar",   "← → Home End ile satırda gezin; Del sil, Ctrl+U/K başa/sona kadar sil, ↑ ↓ geçmiş" },
    { "; && ||", "zincir: a ; b (sırayla), a && b (a başarılıysa), a || b (a başarısızsa)" },
    { "AD=değer", "değişken: A=5; echo $A ${A}; $? son çıkış kodu, ~ = $EV; set, unset AD" },
    { "set",     "değişkenleri listele" },
    { "export",  "ortama koy (programlar görür): export AD=değer; A=1 program (sadece o komuta)" },
    { "unset",   "değişkeni sil: unset AD" },
    { ".kabukrc", "/ev/.kabukrc açılışta çalışır (değişkenler, cd ...)" },
    { "if",      "if [ -d /ev ]; then ...; elif ...; else ...; fi" },
    { "for",     "for x in a b $L; do ...; done; while/until koşul; do ...; done; break, continue" },
    { "test",    "[ -e/-f/-d yol ], [ -z/-n s ], [ a = b ], [ 5 -lt 7 ] (-eq -ne -le -gt -ge), ! ile değil" },
    { "$(..)",   "komut çıktısı: n=$(ls | say), for f in $(ls /ev); do ...; done" },
    { "$((..))", "aritmetik: i=$((i + 1)), $(( (2+3)*4 % 7 )), karşılaştırma 1/0" },
    { "Betik",   "kabuk dosya.sh a b ($0 $1 $# $@, shift, exit n) ya da doğrudan: /ev/b.sh; kabuk -c 'komut'" },
    { "source",  "dosyayı bu kabukta çalıştır: source dosya (ya da . dosya)" },
    { "history", "komut geçmişi" },
    { "exit",    "kabuktan çık (kernel yeniden başlatır)" },
};
#define NUM_BUILTINS (sizeof builtins / sizeof builtins[0])

static void cmd_help(void) {
    color(RENK_TURUNCU); printf("Kabuk komutları (ring 3)\n"); color(RENK_NORMAL);
    for (size_t i = 0; i < NUM_BUILTINS; i++) {
        color(RENK_TURUNCU); printf("  %-9s", builtins[i][0]); color(RENK_NORMAL);
        printf("%s\n", builtins[i][1]);
    }
    color(RENK_TURUNCU); printf("Programlar (/bin)\n  "); color(RENK_NORMAL);
    static struct anka_dirent e[64];
    long n = readdir("/bin", e, 64);
    for (long i = 0; i < n; i++) printf("%s ", e[i].name);
    printf("\n");
    n = readdir("/programlar", e, 64);
    if (n > 0) {
        color(RENK_TURUNCU); printf("Kurulan programlar (/programlar, kur)\n  "); color(RENK_NORMAL);
        for (long i = 0; i < n; i++) printf("%s ", e[i].name);
        printf("\n");
    }
    color(RENK_TURUNCU); printf("Çekirdek komutları\n"); color(RENK_NORMAL);
    static char list[4096];
    kcmd_list(list, sizeof list);
    for (char *p = list; *p; ) {
        char *tab = strchr(p, '\t'), *nl = strchr(p, '\n');
        if (!tab || !nl) break;
        *tab = '\0';
        *nl = '\0';
        bool dup = false;
        for (size_t i = 0; i < NUM_BUILTINS; i++) if (!strcmp(p, builtins[i][0])) dup = true;
        if (!dup) {
            color(RENK_MAVI); printf("  %-9s", p); color(RENK_NORMAL);
            printf("%s\n", tab + 1);
        }
        p = nl + 1;
    }
}

// ---- çalıştırma ------------------------------------------------------------------

// Arama sırası: /bin (sistem), /programlar (kur ile kurulanlar; diske kaydedilir)
static bool program_path(const char *name, char *path, size_t size) {
    struct anka_stat st;
    if (strchr(name, '/')) {
        snprintf(path, size, "%s", name);
        return stat(path, &st) == 0 && !st.type;
    }
    static const char *dirs[] = { "/bin", "/programlar" };
    for (int i = 0; i < 2; i++) {
        snprintf(path, size, "%s/%s", dirs[i], name);
        if (stat(path, &st) == 0 && !st.type) return true;
    }
    return false;
}

// ---- Tab tamamlama ----------------------------------------------------------------
// Satırın sonundaki kelimeyi tamamlar. Boru/satır başındaki ilk kelime komut adıdır (kabuk komutları,
// /bin, /programlar, çekirdek komutları); diğerleri (ve '/' içeren ilk kelime) dosya yoludur.
// Tek eşleşme: tamamlanır, ardından dizinse '/', dosyaysa boşluk. Çok eşleşme: ortak önek eklenir;
// eklenecek bir şey kalmamışsa seçenekler listelenir. Eklenen metin tırnak durumuna göre kaçışlanır.
#define MAX_MATCH 160
static char matches[MAX_MATCH][64];
static bool match_dir[MAX_MATCH];
static int nmatch;

static void add_match(const char *name, bool dir, const char *prefix, size_t plen) {
    if (nmatch >= MAX_MATCH || strncmp(name, prefix, plen)) return;
    if (name[0] == '.' && (plen == 0 || prefix[0] != '.')) return;    // gizli dosyalar: '.' yazılırsa
    for (int i = 0; i < nmatch; i++) if (!strcmp(matches[i], name)) return;
    snprintf(matches[nmatch], sizeof matches[0], "%s", name);
    match_dir[nmatch++] = dir;
}

// Tamamlanan metni, kelimenin o anki tırnak durumuna uygun yazar
static void insert_escaped(const char *s, size_t n, char quote) {
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        bool esc = quote == '"' ? (c == '"' || c == '\\')
                 : !quote && (c == ' ' || c == '\'' || c == '"' || c == '\\' || c == '|' || c == '>' || c == '&');
        if (esc && !insert_text("\\", 1)) return;
        if (!insert_text(&c, 1)) return;
    }
}

static void add_commands(const char *prefix, size_t plen) {
    for (size_t i = 0; i < NUM_BUILTINS; i++) {
        const char *b = builtins[i][0];
        if (b[0] >= 'a' && b[0] <= 'z' && !strchr(b, ' ')) add_match(b, false, prefix, plen);
    }
    static struct anka_dirent e[96];
    static const char *dirs[] = { "/bin", "/programlar" };
    for (int d = 0; d < 2; d++) {
        long n = readdir(dirs[d], e, 96);
        for (long i = 0; i < n; i++) if (!e[i].type) add_match(e[i].name, false, prefix, plen);
    }
    static char list[4096];
    if (kcmd_list(list, sizeof list) < 0) return;
    for (char *p = list; *p; ) {
        char *tab = strchr(p, '\t'), *nl = strchr(p, '\n');
        if (!tab || !nl) break;
        *tab = '\0';
        add_match(p, false, prefix, plen);
        p = nl + 1;
    }
}

static void list_matches(void) {
    for (int i = 1; i < nmatch; i++)                 // ada göre sırala
        for (int j = i; j > 0 && strcmp(matches[j - 1], matches[j]) > 0; j--) {
            char t[64]; bool td = match_dir[j];
            memcpy(t, matches[j], 64); memcpy(matches[j], matches[j - 1], 64); memcpy(matches[j - 1], t, 64);
            match_dir[j] = match_dir[j - 1]; match_dir[j - 1] = td;
        }
    size_t w = 0;
    for (int i = 0; i < nmatch; i++) { size_t l = utf8_len(matches[i]) + match_dir[i]; if (l > w) w = l; }
    w += 2;
    int per_row = (int)(78 / w);
    if (per_row < 1) per_row = 1;
    write("\n", 1);
    for (int i = 0; i < nmatch; i++) {
        if (match_dir[i]) color(RENK_YOL);
        bool last = i % per_row == per_row - 1 || i == nmatch - 1;
        if (last) printf("%s%s\n", matches[i], match_dir[i] ? "/" : "");
        else print_padded(matches[i], match_dir[i] ? "/" : "", w);
        color(RENK_NORMAL);
    }
    prompt();
    write(line, line_len);
    cursor_back(utf8_len(line + line_pos));
}

static void complete(void) {
    // Satırı tokenize gibi gez: son kelimenin tırnaksız hâli, tırnak durumu ve komut yeri mi
    static char word[LINE_MAX + 1];
    size_t wl = 0;
    char quote = 0;
    bool in_word = false, redir_next = false, is_cmd = true;
    int words = 0;                                  // bu boru aşamasındaki kelime sayısı
    char saved = line[line_pos];
    line[line_pos] = '\0';                         // imlece kadar olan kısım tamamlanır
    for (const char *s = line; *s; ) {
        if (!in_word) {
            if (*s == ' ' || *s == '\t') { s++; continue; }
            if (*s == '|' || *s == ';') { words = 0; redir_next = false; s++; continue; }
            if (s[0] == '&' && s[1] == '&') { words = 0; redir_next = false; s += 2; continue; }
            if (*s == '>') { redir_next = true; s += s[1] == '>' ? 2 : 1; continue; }
            if (s[0] == '2' && s[1] == '>') {
                if (s[2] == '&' && s[3] == '1') s += 4;
                else { redir_next = true; s += s[2] == '>' ? 3 : 2; }
                continue;
            }
            if (*s == '&' && (s[1] == ' ' || !s[1])) { s++; continue; }
            in_word = true;
            wl = 0;
            is_cmd = words == 0 && !redir_next;
            if (!redir_next) words++;
            redir_next = false;
        }
        if (quote == '\'') {
            if (*s == '\'') quote = 0; else word[wl++] = *s;
            s++;
        } else if (quote == '"') {
            if (*s == '\\' && (s[1] == '"' || s[1] == '\\')) { word[wl++] = s[1]; s += 2; continue; }
            if (*s == '"') quote = 0; else word[wl++] = *s;
            s++;
        } else if (word_end(s)) {
            in_word = false;
        } else if (*s == '\'' || *s == '"') {
            quote = *s++;
        } else if (*s == '\\' && s[1]) {
            word[wl++] = s[1];
            s += 2;
        } else {
            word[wl++] = *s++;
        }
    }
    line[line_pos] = saved;
    if (!in_word) { wl = 0; is_cmd = words == 0 && !redir_next; }
    word[wl] = '\0';

    nmatch = 0;
    const char *base = word;
    if (is_cmd && !strchr(word, '/')) {
        add_commands(word, wl);
    } else {
        char dir[LINE_MAX + 1];
        char *slash = strrchr(word, '/');
        if (slash) {
            size_t dl = (size_t)(slash - word);
            memcpy(dir, word, dl ? dl : 1);
            dir[dl ? dl : 1] = '\0';
            base = slash + 1;
        } else {
            snprintf(dir, sizeof dir, ".");
        }
        static struct anka_dirent e[MAX_MATCH];
        long n = readdir(dir, e, MAX_MATCH);
        size_t bl = strlen(base);
        for (long i = 0; i < n; i++)
            add_match(e[i].name, e[i].type != 0, base, bl);
    }
    if (nmatch == 0) return;

    size_t bl = strlen(base), common = strlen(matches[0]);
    for (int i = 1; i < nmatch; i++) {
        size_t j = 0;
        while (j < common && matches[i][j] == matches[0][j]) j++;
        common = j;
    }
    while (common > bl && ((unsigned char)matches[0][common] & 0xC0) == 0x80) common--;  // UTF-8 ortasında kesme
    if (nmatch == 1) {
        insert_escaped(matches[0] + bl, common - bl, quote);
        if (match_dir[0]) insert_text("/", 1);
        else {
            if (quote) insert_text(&quote, 1);
            insert_text(" ", 1);
        }
    } else if (common > bl) {
        insert_escaped(matches[0] + bl, common - bl, quote);
    } else {
        list_matches();
    }
}

// Kabuk komutu ya da çekirdek komutu çalıştırır; ikisi de değilse false
static bool run_internal(int argc, char **argv);

static bool execute(int argc, char **argv) {
    const char *c = argv[0];
    bool background = false;
    if (argc > 1 && argv[argc - 1] == op_bg) { background = true; argc--; }

    if (!strcmp(c, "exit") || !strcmp(c, "çık")) {
        if (argc > 1) last_status = atoi(argv[1]);
        exit_requested = true;
        return false;
    }
    char path[300];
    if (program_path(c, path, sizeof path)) { run_program(argc, argv, background); return true; }
    if (!run_internal(argc, argv)) {
        last_status = 127;
        color(RENK_KIRMIZI); eprintf("Bilinmeyen komut: %s", c); color(RENK_NORMAL);
        eprintf(" (help)\n");
    }
    return true;
}

static bool run_internal(int argc, char **argv) {
    const char *c = argv[0];
    last_status = 0;
    if (!strcmp(c, "help")) cmd_help();
    else if (!strcmp(c, "test") || !strcmp(c, "[")) last_status = cmd_test(argc, argv);
    else if (!strcmp(c, "true") || !strcmp(c, ":")) last_status = 0;
    else if (!strcmp(c, "false")) last_status = 1;
    else if (!strcmp(c, "shift")) {
        int n = argc > 1 ? atoi(argv[1]) : 1;
        if (n < 0 || n >= posc) last_status = 1;
        else { posv[n] = posv[0]; posv += n; posc -= n; }
    }
    else if (!strcmp(c, "source") || !strcmp(c, ".")) {
        if (argc < 2) { eprintf("Kullanım: source dosya\n"); last_status = 2; }
        else last_status = run_file(argv[1]);
    }
    else if (!strcmp(c, "set")) {
        for (int i = 0; i < nvars; i++) printf("%s%s=%s\n", getenv(vars[i].name) ? "export " : "", vars[i].name, vars[i].value);
    }
    else if (!strcmp(c, "unset")) for (int i = 1; i < argc; i++) var_unset(argv[i]);
    else if (!strcmp(c, "export")) {        // ortama koy: başlatılan programlar görür (getenv)
        if (argc == 1) {
            static char env[8192];
            long n = env_list(env, sizeof env);
            if (n > (long)sizeof env) n = sizeof env;
            for (long i = 0; i < n; i += (long)strlen(env + i) + 1) printf("export %s\n", env + i);
        }
        for (int i = 1; i < argc; i++) {
            char *eq = strchr(argv[i], '=');
            if (eq && is_assignment(argv[i])) {
                *eq = '\0';
                if (!var_assign(argv[i], eq + 1, true)) { eprintf("kabuk: değişken tablosu dolu\n"); last_status = 1; }
            } else if (!eq && var_char(argv[i][0], true)) {
                const char *v = var_get(argv[i]);
                if (v) setenv(argv[i], v);
                else { eprintf("export: %s tanımlı değil\n", argv[i]); last_status = 1; }
            } else {
                eprintf("Kullanım: export AD=değer | export AD\n");
                last_status = 2;
            }
        }
    }
    else if (!strcmp(c, "ls")) cmd_ls(argc, argv);
    else if (!strcmp(c, "cd")) {
        const char *p = argc > 1 ? argv[1] : "/";
        long r = chdir(p);
        if (r < 0) error("cd", p, r);
    }
    else if (!strcmp(c, "pwd")) { char b[256]; getcwd(b, sizeof b); printf("%s\n", b); }
    else if (!strcmp(c, "cat")) cmd_cat(argc, argv);
    else if (!strcmp(c, "echo")) cmd_echo(argc, argv);
    else if (!strcmp(c, "tree")) cmd_tree(argc, argv);
    else if (!strcmp(c, "cp")) cmd_cp(argc, argv);
    else if (!strcmp(c, "mkdir") || !strcmp(c, "rm") || !strcmp(c, "touch")) {
        bool flag = argc > 1 && (!strcmp(argv[1], "-p") || !strcmp(argv[1], "-r"));
        int first = flag ? 2 : 1;
        if (argc <= first) { eprintf("Kullanım: %s %syol\n", c, c[0] == 't' ? "" : "[-p|-r] "); return true; }
        for (int i = first; i < argc; i++) {
            long r = c[0] == 'm' ? mkdir(argv[i], flag)
                   : c[0] == 'r' ? unlink(argv[i], flag)
                                 : file_write(argv[i], "", 0, true);
            if (r < 0) error(c, argv[i], r);
        }
    }
    else if (!strcmp(c, "ps")) cmd_ps();
    else if (!strcmp(c, "kill")) {
        if (argc < 2) eprintf("Kullanım: kill <id>\n");
        else if (kill(atoi(argv[1])) < 0) printf("Görev #%s bulunamadı ya da sonlandırılamaz\n", argv[1]);
        else printf("Görev #%s'e durma sinyali gönderildi\n", argv[1]);
    }
    else if (!strcmp(c, "jobs")) cmd_jobs();
    else if (!strcmp(c, "history")) for (int i = 0; i < hist_count; i++) printf("%3d  %s\n", i + 1, history[i]);
    else {
        long r = kcmd(argv, argc);
        if (r == E_KOMUT_YOK) return false;
        if (r < 0) last_status = 1;
    }
    return true;
}

// ---- boru hatları: a | b | c > dosya ---------------------------------------------
// İlk aşama kabuk/çekirdek komutu ya da program olabilir; sonrakiler /bin programları olmalı.
// "> dosya" boru hattının sonuna 'yaz dosya' programı eklenerek yapılır.

#define MAX_STAGES 6

static void run_pipeline(char **tok, int ntok) {
    ctrl_c_pressed();                 // istemde basılmış eski Ctrl+C bu komutları kesmesin
    last_status = 2;                  // sözdizimi hatasıyla erken dönülürse
    char **stage_argv[MAX_STAGES + 1];
    int stage_argc[MAX_STAGES + 1], n = 0;
    char *yaz_argv[4] = { "yaz", NULL, NULL, NULL };

    // Standart hata yönlendirmeleri (hattın herhangi bir yerinde, tüm hatta uygulanır)
    const char *err_file = NULL;
    bool err_app = false, err_to_out = false;
    int m = 0;
    for (int i = 0; i < ntok; i++) {
        if (tok[i] == op_err || tok[i] == op_err_app) {
            if (i + 1 >= ntok || is_op(tok[i + 1])) { eprintf("Kullanım: komut 2> dosya\n"); return; }
            err_file = tok[i + 1];
            err_app = tok[i] == op_err_app;
            i++;
            continue;
        }
        if (tok[i] == op_err_out) { err_to_out = true; continue; }
        if (tok[i] == op_bg) { eprintf("kabuk: & boru hattı ve yönlendirmelerle birlikte desteklenmiyor\n"); return; }
        tok[m++] = tok[i];
    }
    ntok = m;
    if (!ntok) { eprintf("Boru hattı sözdizimi hatası\n"); return; }

    // Aşamalara böl ve sondaki yönlendirmeyi ayır
    int start = 0;
    for (int i = 0; i <= ntok; i++) {
        bool end = i == ntok || tok[i] == op_pipe || tok[i] == op_out || tok[i] == op_app;
        if (!end) continue;
        if (i == start || n == MAX_STAGES) { printf("Boru hattı sözdizimi hatası\n"); return; }
        stage_argv[n] = &tok[start];
        stage_argc[n++] = i - start;
        if (i < ntok && (tok[i] == op_out || tok[i] == op_app)) {
            if (i + 2 != ntok) { eprintf("Kullanım: komut > dosya (dosya adı en sonda)\n"); return; }
            yaz_argv[1] = tok[i + 1];
            yaz_argv[2] = tok[i] == op_app ? "-a" : NULL;
            stage_argv[n] = yaz_argv;
            stage_argc[n++] = tok[i] == op_app ? 3 : 2;
            break;
        }
        start = i + 1;
    }

    char paths[MAX_STAGES + 1][300];
    bool internal0 = !program_path(stage_argv[0][0], paths[0], sizeof paths[0]);
    for (int i = 1; i < n; i++) {
        if (!program_path(stage_argv[i][0], paths[i], sizeof paths[i])) {
            color(RENK_KIRMIZI);
            printf("'%s' bir program değil: borunun ikinci ve sonraki aşamaları program olmalı\n", stage_argv[i][0]);
            color(RENK_NORMAL);
            return;
        }
    }

    int pipes[MAX_STAGES][2];
    for (int i = 0; i < n - 1; i++) {
        if (pipe(pipes[i]) < 0) { printf("pipe oluşturulamadı\n"); return; }
    }
    // 2> dosya: hata çıktısını bir 'yaz' sürecine boru ile ver; aşamalar kabuğun stderr'ini devralır
    int ep[2] = { -1, -1 };
    int prev_err = -100;              // geri yüklenecek hata çıktısı (betik kendi 2> altında olabilir)
    long err_pid = -1;
    if (err_file) {
        char yp[300];
        char *ea[4] = { "yaz", (char *)err_file, err_app ? "-a" : NULL, NULL };
        if (!program_path("yaz", yp, sizeof yp) || pipe(ep) < 0) { eprintf("kabuk: 2> için boru kurulamadı\n"); return; }
        err_pid = spawn_io(yp, ea, err_app ? 3 : 2, ep[0], -1);
        close(ep[0]);
        if (err_pid < 0) { close(ep[1]); error("yaz", err_file, err_pid); return; }
        prev_err = set_stderr(ep[1]);
    } else if (err_to_out) {
        prev_err = set_stderr(-2);
    }

    long pids[MAX_STAGES + 1];
    int codes[MAX_STAGES + 1] = { 0 };
    int alive = 0;
    for (int i = internal0 ? 1 : 0; i < n; i++) {
        int in = i > 0 ? pipes[i - 1][0] : -1, out = i < n - 1 ? pipes[i][1] : -1;
        // spawn argümanları kendi dizisi olsun (stage_argv tok'un içini gösteriyor; uzunluk kadar kopya)
        char *args[MAX_ARGS + 2];
        int ac = stage_argc[i] < MAX_ARGS ? stage_argc[i] : MAX_ARGS;
        const char *xpath;
        ac = exec_argv(paths[i], stage_argv[i], ac, args, &xpath);
        pids[i] = spawn_io(xpath, args, ac, in, out);
        if (pids[i] < 0) error(stage_argv[i][0], "başlatılamadı", pids[i]);
        else alive++;
    }
    // Çocuklara verilen uçların kendi kopyalarını kapat: yoksa okuyanlar hiç EOF görmez
    for (int i = 0; i < n - 1; i++) {
        close(pipes[i][0]);
        if (!(internal0 && i == 0)) close(pipes[i][1]);
    }
    if (internal0) {
        int out = n > 1 ? pipes[0][1] : -1;
        int prev_out = out >= 0 ? set_stdout(out) : -100;
        if (!run_internal(stage_argc[0], stage_argv[0])) {
            last_status = 127;
            color(RENK_KIRMIZI); eprintf("Bilinmeyen komut: %s\n", stage_argv[0][0]); color(RENK_NORMAL);
        }
        codes[0] = last_status;
        if (prev_out != -100) set_stdout(prev_out);
        if (out >= 0) close(out);     // yazan uç kapandı: sonraki aşama EOF görür
    }
    if (prev_err != -100) set_stderr(prev_err);
    if (ep[1] >= 0) close(ep[1]);     // hata borusunun kabuktaki ucu: aşamalar bitince 'yaz' EOF görür

    // Hepsini bekle; Ctrl+C hepsini durdurur
    bool interrupted = false;
    bool done[MAX_STAGES + 1] = { false };
    while (alive > 0) {
        if (!interrupted && ctrl_c_pressed()) {
            interrupted = true;
            for (int i = 0; i < n; i++) if (!done[i] && !(internal0 && i == 0) && pids[i] > 0) kill(pids[i]);
        }
        for (int i = internal0 ? 1 : 0; i < n; i++) {
            if (done[i] || pids[i] < 0) continue;
            long r = wait_pid(pids[i], false);
            if (r == E_CALISIYOR) continue;
            done[i] = true;
            codes[i] = (int)r;
            alive--;
        }
        if (alive) sleep_ms(5);
    }
    if (err_pid > 0) wait_pid(err_pid, true);    // hata dosyası tamamen yazılsın
    if (interrupted) { while (key_ready()) read_key(); printf("^C\n"); }
    int last = codes[n - 1];
    last_status = interrupted ? 130 : last;
    if (interrupted) aborted = true;
    if (last != 0 && last != 141 && !interrupted && !(internal0 && n == 1)) {   // kabuk komutu hatasını zaten yazdı
        color(RENK_SOLUK); eprintf("[%s çıkış kodu %d]\n", stage_argv[n - 1][0], last); color(RENK_NORMAL);
    }
}

// ---- komut listeleri: a ; b, a && b, a || b ----------------------------------------
// Satır önce (tırnakları gözeterek) bu işleçlerden bölünür; her parça çalıştırılmadan hemen önce
// ayrıştırılır ki önceki parçadaki atama ($A) ya da çıkış kodu ($?) görülsün.
enum { LIST_SEQ, LIST_AND, LIST_OR };

// Bir parçayı çalıştırır; false: kabuktan çık
static bool run_segment(const char *seg) {
    static char *tokv[MAX_ARGS * 4];
    char **argv = tokv;
    int argc = tokenize(seg, argv);
    if (argc < 0) { color(RENK_KIRMIZI); eprintf("kabuk: %s\n", tok_error); color(RENK_NORMAL); last_status = 2; return true; }
    // Baştaki AD=değer kelimeleri: tek başınaysa kabuk değişkeni atar; ardından komut geliyorsa
    // (A=1 program) değerler sadece o komutun ortamına verilir, sonra eski hâline döner.
    int first = 0;
    while (first < argc && !is_op(argv[first]) && is_assignment(argv[first])) first++;
    for (int i = 0; i < first; i++) *strchr(argv[i], '=') = '\0';
    if (first == argc) {
        for (int i = 0; i < first; i++)
            if (!var_assign(argv[i], argv[i] + strlen(argv[i]) + 1, false)) {
                eprintf("kabuk: değişken tablosu dolu\n"); last_status = 1; return true;
            }
        last_status = 0;
        return true;
    }
    char *saved[MAX_ARGS];
    static char names_store[8][MAX_ARGS][32];         // iç içe (source) çağrılar tokbuf'ı ezebilir
    static int nest;
    if (first > MAX_ARGS) first = MAX_ARGS;
    char (*names)[32] = names_store[nest < 8 ? nest : 7];
    for (int i = 0; i < first; i++) {
        snprintf(names[i], 32, "%s", argv[i]);
        const char *old = getenv(argv[i]);
        saved[i] = NULL;
        if (old && (saved[i] = malloc(strlen(old) + 1))) strcpy(saved[i], old);
        setenv(argv[i], argv[i] + strlen(argv[i]) + 1);
    }
    char **cmd = argv + first;
    int cmdc = argc - first;
    bool piped = false, keep = true;
    for (int i = 0; i < cmdc; i++) if (is_op(cmd[i]) && !(cmd[i] == op_bg && i == cmdc - 1)) piped = true;
    nest++;
    if (piped) run_pipeline(cmd, cmdc);
    else keep = execute(cmdc > MAX_ARGS ? MAX_ARGS : cmdc, cmd);
    nest--;
    for (int i = 0; i < first; i++) {
        if (saved[i]) { setenv(names[i], saved[i]); free(saved[i]); }
        else unsetenv(names[i]);
    }
    return keep;
}

// false: kabuktan çık
static bool run_line(const char *text) {
    char *seg = malloc(strlen(text) + 1);
    if (!seg) return true;
    bool keep = true;
    int next_kind = LIST_SEQ;
    const char *s = text;
    while (*s) {
        // Parçanın sonunu bul (tırnak ve kaçışların içindeki işleçler sayılmaz)
        const char *e = s;
        char q = 0;
        int kind = -1;
        size_t skip = 0;
        for (; *e; e++) {
            if (q == '\'') { if (*e == '\'') q = 0; continue; }
            if (q == '"') { if (*e == '\\' && e[1]) e++; else if (*e == '"') q = 0; continue; }
            if (*e == '\'' || *e == '"') { q = *e; continue; }
            if (*e == '\\' && e[1]) { e++; continue; }
            if (*e == '$' && e[1] == '(') { size_t x = subst_end(e); if (x) { e += x; continue; } }
            if (*e == ';') { kind = LIST_SEQ; skip = 1; break; }
            if (e[0] == '&' && e[1] == '&') { kind = LIST_AND; skip = 2; break; }
            if (e[0] == '|' && e[1] == '|') { kind = LIST_OR; skip = 2; break; }
        }
        size_t n = (size_t)(e - s);
        if (keep == false) break;
        memcpy(seg, s, n);
        seg[n] = '\0';
        bool blank = true;
        for (size_t i = 0; i < n; i++) if (seg[i] != ' ' && seg[i] != '\t') blank = false;
        if (blank && kind >= 0) {
            color(RENK_KIRMIZI); eprintf("kabuk: '%s' öncesinde komut yok\n", kind == LIST_SEQ ? ";" : kind == LIST_AND ? "&&" : "||");
            color(RENK_NORMAL);
            last_status = 2;
            break;
        }
        bool run = next_kind == LIST_SEQ || (next_kind == LIST_AND && last_status == 0) || (next_kind == LIST_OR && last_status != 0);
        if (run && !blank && !run_segment(seg)) keep = false;
        if (kind < 0 || !keep || aborted) break;
        next_kind = kind;
        s = e + skip;
    }
    free(seg);
    return keep;
}

// ---- betikler: ifadeler ve denetim yapıları --------------------------------------
// Metin, tırnakları gözeterek satır sonları ve ';' ile ifadelere bölünür ('#' ile başlayan kelimeden
// satır sonuna kadar yorum). İfadenin ilk kelimesi if/elif/else/fi, for/while/until/do/done ise
// yapı kurulur; diğerleri run_line ile (&& || ile) çalışır. Döngü gövdesi her turda yeniden
// ayrıştırılır, böylece değişkenler güncel olur.
struct stmts { char **v; int n, cap; };

static bool is_kw(const char *s, const char *kw) {
    size_t l = strlen(kw);
    return !strncmp(s, kw, l) && (s[l] == '\0' || s[l] == ' ' || s[l] == '\t');
}

static const char *after_kw(const char *s) {
    while (*s && *s != ' ' && *s != '\t') s++;
    while (*s == ' ' || *s == '\t') s++;
    return s;
}

static void st_add(struct stmts *st, const char *s, size_t n) {
    while (n && (*s == ' ' || *s == '\t' || *s == '\r')) { s++; n--; }
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) n--;
    if (!n) return;
    // "then komut", "else komut", "do komut": anahtar kelime ayrı ifade olsun
    static const char *const lead[] = { "then", "else", "do" };
    for (int k = 0; k < 3; k++) {
        size_t l = strlen(lead[k]);
        if (n > l && !strncmp(s, lead[k], l) && (s[l] == ' ' || s[l] == '\t')) {
            st_add(st, s, l);
            st_add(st, s + l, n - l);
            return;
        }
    }
    if (st->n == st->cap) {
        int nc = st->cap ? st->cap * 2 : 32;
        char **nv = realloc(st->v, (size_t)nc * sizeof *nv);
        if (!nv) return;
        st->v = nv;
        st->cap = nc;
    }
    char *c = malloc(n + 1);
    if (!c) return;
    memcpy(c, s, n);
    c[n] = '\0';
    st->v[st->n++] = c;
}

// false: ';' öncesinde komut yok
static bool st_split(const char *t, struct stmts *st) {
    const char *start = t;
    char q = 0;
    for (const char *p = t; ; p++) {
        char c = *p;
        if (!c) { st_add(st, start, (size_t)(p - start)); return true; }
        if (q == '\'') { if (c == '\'') q = 0; continue; }
        if (q == '"') { if (c == '\\' && p[1]) p++; else if (c == '"') q = 0; continue; }
        if (c == '\'' || c == '"') { q = c; continue; }
        if (c == '\\' && p[1]) { p++; continue; }
        if (c == '$' && p[1] == '(') {                 // $( ... ) içi bölünmez
            size_t e = subst_end(p);
            if (e) { p += e; continue; }
        }
        if (c == '#' && (p == t || p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n' || p[-1] == ';')) {
            st_add(st, start, (size_t)(p - start));
            while (p[1] && p[1] != '\n') p++;
            start = p + 1;
            continue;
        }
        if (c == ';') {
            const char *b = start;
            while (b < p && (*b == ' ' || *b == '\t' || *b == '\r' || *b == '\n')) b++;
            if (b == p) return false;
        }
        if (c == '\n' || c == ';') { st_add(st, start, (size_t)(p - start)); start = p + 1; }
    }
}

static void st_free(struct stmts *st) {
    for (int i = 0; i < st->n; i++) free(st->v[i]);
    free(st->v);
}

enum { FLOW_NEXT, FLOW_EXIT, FLOW_BREAK, FLOW_CONT };
static int loop_depth;

static bool opens_block(const char *s) { return is_kw(s, "if") || is_kw(s, "for") || is_kw(s, "while") || is_kw(s, "until"); }
static bool closes_block(const char *s) { return is_kw(s, "fi") || is_kw(s, "done"); }

// [i, end) içinde aynı derinlikteki ilk kw1 ya da kw2; yoksa -1
static int find_kw(char **v, int i, int end, const char *kw1, const char *kw2) {
    int d = 0;
    for (; i < end; i++) {
        if (d == 0 && (is_kw(v[i], kw1) || (kw2 && is_kw(v[i], kw2)))) return i;
        if (opens_block(v[i])) d++;
        else if (closes_block(v[i]) && --d < 0) return -1;
    }
    return -1;
}

static int syntax(const char *msg) {
    color(RENK_KIRMIZI); eprintf("kabuk: sözdizimi hatası: %s\n", msg); color(RENK_NORMAL);
    last_status = 2;
    return FLOW_EXIT;
}

static int run_simple(const char *s) {
    if (!*s) return FLOW_NEXT;
    if (!run_line(s) || aborted) return FLOW_EXIT;
    return FLOW_NEXT;
}

static bool loop_interrupted(void) {
    if (!ctrl_c_pressed()) return false;
    while (key_ready()) read_key();
    printf("^C\n");
    aborted = true;
    last_status = 130;
    return true;
}

static int exec_block(char **v, int from, int to);

// do ... done gövdesi; döngü devam etmeli mi (FLOW_NEXT) yoksa çıkılmalı mı
static int run_body(char **v, int from, int to, bool *stop) {
    loop_depth++;
    int r = exec_block(v, from, to);
    loop_depth--;
    *stop = r == FLOW_BREAK || r == FLOW_EXIT;
    return r == FLOW_EXIT ? FLOW_EXIT : FLOW_NEXT;
}

static int exec_block(char **v, int from, int to) {
    for (int i = from; i < to; ) {
        if (aborted || exit_requested) return FLOW_EXIT;
        const char *s = v[i];
        if (is_kw(s, "if")) {
            int fi = find_kw(v, i + 1, to, "fi", NULL);
            if (fi < 0) return syntax("'if' için 'fi' eksik");
            int c = i;
            bool taken = false;
            while (c < fi && !taken) {
                if (is_kw(v[c], "else")) { taken = true; int r = exec_block(v, c + 1, fi); if (r) return r; break; }
                int th = find_kw(v, c + 1, fi, "then", NULL);
                if (th < 0) return syntax("'then' eksik");
                int nx = find_kw(v, th + 1, fi, "elif", "else");
                if (nx < 0) nx = fi;
                int r = run_simple(after_kw(v[c]));
                if (!r) r = exec_block(v, c + 1, th);
                if (r) return r;
                if (last_status == 0) { taken = true; r = exec_block(v, th + 1, nx); if (r) return r; }
                c = nx;
            }
            if (!taken) last_status = 0;
            i = fi + 1;
            continue;
        }
        if (is_kw(s, "while") || is_kw(s, "until")) {
            bool until = is_kw(s, "until");
            int dd = find_kw(v, i + 1, to, "do", NULL);
            int dn = dd < 0 ? -1 : find_kw(v, dd + 1, to, "done", NULL);
            if (dn < 0) return syntax("döngü için 'do ... done' eksik");
            int status = 0;
            for (;;) {
                if (loop_interrupted()) return FLOW_EXIT;
                int r = run_simple(after_kw(s));
                if (!r) r = exec_block(v, i + 1, dd);
                if (r) return r;
                if ((last_status == 0) == until) break;
                bool stop;
                if (run_body(v, dd + 1, dn, &stop)) return FLOW_EXIT;
                status = last_status;
                if (stop) break;
            }
            last_status = status;
            i = dn + 1;
            continue;
        }
        if (is_kw(s, "for")) {
            int dd = find_kw(v, i + 1, to, "do", NULL);
            int dn = dd < 0 ? -1 : find_kw(v, dd + 1, to, "done", NULL);
            if (dn < 0) return syntax("'for' için 'do ... done' eksik");
            static char *tv[MAX_ARGS * 4];
            int tc = tokenize(after_kw(s), tv);
            if (tc < 0) return syntax(tok_error);
            if (tc < 1 || !var_char(tv[0][0], true) || (tc > 1 && strcmp(tv[1], "in")))
                return syntax("for AD in kelimeler; do ...; done");
            // Kelimeler tokbuf'ta; gövde onu ezer: kopyala
            char name[32];
            snprintf(name, sizeof name, "%s", tv[0]);
            int nw = tc > 1 ? tc - 2 : (posc > 0 ? posc - 1 : 0);
            char **words = malloc((size_t)(nw + 1) * sizeof *words);
            if (!words) return FLOW_EXIT;
            for (int k = 0; k < nw; k++) {
                const char *w = tc > 1 ? tv[k + 2] : posv[k + 1];
                words[k] = malloc(strlen(w) + 1);
                if (words[k]) strcpy(words[k], w);
            }
            int ret = FLOW_NEXT;
            last_status = 0;
            for (int k = 0; k < nw; k++) {
                if (loop_interrupted()) { ret = FLOW_EXIT; break; }
                var_assign(name, words[k] ? words[k] : "", false);
                bool stop;
                if (run_body(v, dd + 1, dn, &stop)) { ret = FLOW_EXIT; break; }
                if (stop) break;
            }
            for (int k = 0; k < nw; k++) free(words[k]);
            free(words);
            if (ret) return ret;
            i = dn + 1;
            continue;
        }
        if (is_kw(s, "break") || is_kw(s, "continue")) {
            if (!loop_depth) return syntax("döngü dışında break/continue");
            return is_kw(s, "break") ? FLOW_BREAK : FLOW_CONT;
        }
        if (is_kw(s, "then") || is_kw(s, "elif") || is_kw(s, "else") || is_kw(s, "fi") || is_kw(s, "do") || is_kw(s, "done")) {
            static char m[64];
            snprintf(m, sizeof m, "beklenmeyen '%s'", s);
            char *sp = strchr(m + 13, ' ');
            if (sp) { sp[0] = '\''; sp[1] = '\0'; }
            return syntax(m);
        }
        int r = run_simple(s);
        if (r) return r;
        i++;
    }
    return FLOW_NEXT;
}

// Metni (satır ya da betik) çalıştırır
static void run_text(const char *text) {
    struct stmts st = { 0 };
    if (!st_split(text, &st)) {
        st_free(&st);
        syntax("';' öncesinde komut yok");
        return;
    }
    int saved_depth = loop_depth;
    loop_depth = 0;
    exec_block(st.v, 0, st.n);
    loop_depth = saved_depth;
    st_free(&st);
}

// Dosyayı bu kabukta çalıştırır (source, .kabukrc, betik); çıkış kodu
static int run_file(const char *path) {
    static int depth;
    if (depth >= 8) { eprintf("kabuk: source çok derin\n"); return 2; }
    struct anka_stat st;
    if (stat(path, &st) < 0 || st.type) { eprintf("kabuk: %s okunamadı\n", path); return 127; }
    char *buf = malloc(st.size + 1);
    if (!buf) return 1;
    long n = file_read(path, buf, st.size);
    buf[n > 0 ? n : 0] = '\0';
    depth++;
    last_status = 0;
    run_text(buf);
    depth--;
    free(buf);
    return last_status;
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
        return last_status;
    }
    if (argc >= 2) {
        posv = argv + 1;                                // $0 betiğin yolu
        posc = argc - 1;
        return run_file(argv[1]);
    }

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
        add_history();
        static char copy[LINE_MAX + 1];
        memcpy(copy, line, line_len + 1);       // line, çalışan komut sırasında değişmesin
        aborted = false;
        run_text(copy);
        if (exit_requested) break;
    }
    printf("Güle güle!\n");
    return last_status;
}
