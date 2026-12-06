// kabuk: komut satırını kelimelere bölme, tırnaklar, değişkenler, $(( )) ve $( ).
#include "kabuk.h"

// Komut satırını parçalar. Kurallar (sh'ye benzer):
//   boşluk ayırır; 'tek tırnak' içi olduğu gibi; "çift tırnak" içinde \" ve \\ kaçışları;
//   tırnak dışında \x tek karakteri korur; tırnaklar kelimenin ortasında da olabilir (a"b c"d -> ab cd).
// Tırnak dışındaki | < > >> 2> 2>> 2>&1 ve en sondaki & işleç olur (sabit işaretçiler: tırnaklı ">" metindir).
char op_pipe[] = "|", op_in[] = "<", op_hstr[] = "<<<", op_out[] = ">", op_app[] = ">>", op_bg[] = "&";
char op_err[] = "2>", op_err_app[] = "2>>", op_err_out[] = "2>&1";
char tokbuf[4096];
const char *tok_error;

// ---- kabuk değişkenleri: AD=değer, $AD, ${AD}, $? (son çıkış kodu), $$ (kabuğun görev no'su), ~ -> $EV
struct kvar vars[MAX_VARS];
int nvars;

bool var_char(char c, bool first) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || (!first && c >= '0' && c <= '9');
}

const char *var_get(const char *name) {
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

void var_unset(const char *name) {
    unsetenv(name);
    for (int i = 0; i < nvars; i++)
        if (!strcmp(vars[i].name, name)) { free(vars[i].value); vars[i] = vars[--nvars]; return; }
}

// AD=değer: kabuk değişkeni; ad ortamdaysa (export edilmişse) ortam da güncellenir
bool var_assign(const char *name, const char *value, bool export) {
    if (!var_set(name, value)) return false;
    if (export || getenv(name)) setenv(name, value);
    return true;
}

// "AD=değer" mi? (ad geçerli bir değişken adı olmalı)
bool is_assignment(const char *t) {
    if (!var_char(*t, true)) return false;
    while (var_char(*t, false)) t++;
    return *t == '=';
}

// ---- $(( )) aritmetiği: tamsayı; + - * / % ( ), karşılaştırma (< <= > >= == !=, 1/0), değişken adları
// (AD, $AD, ${AD}, $1-$9, $#, $?)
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
    if (*ap == '$') {
        ap++;
        if (*ap >= '0' && *ap <= '9') {               // $1 ... $9: konumsal argüman
            int k = *ap++ - '0';
            return k < posc && posv[k] ? atoi(posv[k]) : 0;
        }
        if (*ap == '#') { ap++; return posc > 0 ? posc - 1 : 0; }
        if (*ap == '?') { ap++; return last_status; }
        bool br = *ap == '{';                         // ${AD}
        if (br) ap++;
        if (!var_char(*ap, true)) { aerr = true; return 0; }
        char name[32];
        size_t n = 0;
        while (var_char(*ap, n == 0)) { if (n < sizeof name - 1) name[n++] = *ap; ap++; }
        name[n] = '\0';
        if (br) { if (*ap == '}') ap++; else aerr = true; }
        const char *v = var_get(name);
        return v ? atoi(v) : 0;
    }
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
    else if (s[1] == '!') { snprintf(num, sizeof num, "%ld", last_bg_pid); val = num; used = 2; }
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

bool is_op(const char *t) {
    return t == op_pipe || t == op_in || t == op_hstr || t == op_out || t == op_app || t == op_bg || t == op_err || t == op_err_app || t == op_err_out;
}

bool word_end(const char *s) {
    return !*s || *s == ' ' || *s == '\t' || *s == '|' || *s == '<' || *s == '>' || *s == ';' ||
           (*s == '&' && (s[1] == ' ' || !s[1] || s[1] == '&'));
}


// "$(" konumundan eşleşen ')' konumu (tırnaklar ve iç içe parantezler gözetilir); yoksa 0
size_t subst_end(const char *s) {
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
                bool was_exit = exit_requested, was_ret = returning;
                run_text(inner);
                exit_requested = was_exit;        // $( ) içindeki exit / return sadece onu bitirir
                returning = was_ret;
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
int tokenize(const char *s, char **argv) {
    int argc = 0;
    size_t w = 0;
    tok_error = NULL;
    for (;;) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        if (argc >= MAX_ARGS * 4) { tok_error = "çok fazla kelime"; return -1; }
        if (*s == '|') { argv[argc++] = op_pipe; s++; continue; }
        if (*s == '<') {
            if (s[1] == '<' && s[2] == '<') { argv[argc++] = op_hstr; s += 3; continue; }
            if (s[1] == '<') { tok_error = "<< sonlandırıcı adı eksik (komut << SON)"; return -1; }
            argv[argc++] = op_in; s++; continue;
        }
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

