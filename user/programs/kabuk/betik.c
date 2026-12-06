// kabuk: komut listeleri (; && ||), denetim yapıları ve betik dosyaları.
#include "kabuk.h"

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
    else if (cmdc > MAX_ARGS) {         // sessizce kesmek yerine hata (kernel en fazla MAX_ARGS alır)
        eprintf("kabuk: çok fazla argüman: %d (en fazla %d; boşluklu metni tırnak içine alın)\n", cmdc - 1, MAX_ARGS - 1);
        last_status = 2;
    } else keep = execute(cmdc, cmd);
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
        // "a & b": a arka planda, ardından b ("a &" ayrı ifade). && ve 2>&1 / >& ayırıcı değil.
        if (c == '&') {
            if (p[1] == '&') { p++; continue; }
            if (p > t && p[-1] == '>') continue;
            const char *r = p + 1;
            while (*r == ' ' || *r == '\t') r++;
            if (*r && *r != '\n' && *r != ';') { st_add(st, start, (size_t)(p + 1 - start)); start = p + 1; }
        }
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
void run_text(const char *text) {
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
int run_file(const char *path) {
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

