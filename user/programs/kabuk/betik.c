// kabuk: komut listeleri (; && ||), denetim yapıları ve betik dosyaları.
#include "kabuk.h"

// ---- komut listeleri: a ; b, a && b, a || b ----------------------------------------
// Satır önce (tırnakları gözeterek) bu işleçlerden bölünür; her parça çalıştırılmadan hemen önce
// ayrıştırılır ki önceki parçadaki atama ($A) ya da çıkış kodu ($?) görülsün.
enum { LIST_SEQ, LIST_AND, LIST_OR };

// Bir parçayı çalıştırır; false: kabuktan çık
static bool err_handled;       // bu başarısızlık için ERR/set -e zaten işlendi (iç içe fonksiyonda)
static bool negated;           // son parça "! komut" idi: set -e ve ERR uygulanmaz

static bool run_segment_inner(char **argv, int argc);

static bool run_segment(const char *seg) {
    static char *tokv[MAX_ARGS * 4];
    char **argv = tokv;
    err_handled = false;
    negated = false;
    int argc = tokenize(seg, argv);
    if (argc < 0) { color(RENK_KIRMIZI); eprintf("kabuk: %s\n", tok_error); color(RENK_NORMAL); last_status = 2; return true; }
    // time komut: geçen süreyi standart hataya yazar; ! komut: çıkış kodunu tersine çevirir
    bool timed = argc > 1 && !strcmp(argv[0], "time");
    if (timed) { argv++; argc--; }
    bool neg = false;
    while (argc > 1 && !strcmp(argv[0], "!")) { neg = !neg; argv++; argc--; }
    uint64_t t0 = timed ? uptime_ms() : 0;
    bool keep = run_segment_inner(argv, argc);
    if (timed) { uint64_t ms = uptime_ms() - t0; eprintf("süre: %lu.%03lu sn\n", ms / 1000, ms % 1000); }
    if (neg) last_status = last_status == 0 ? 1 : 0;
    negated = neg;                    // iç içe parçalar (fonksiyon gövdesi) değiştirmiş olabilir
    return keep;
}

static bool run_segment_inner(char **argv, int argc) {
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
    if (xtrace) {                       // set -x: açılmış hâliyle (standart hataya)
        eprintf("+");
        for (int i = 0; i < argc; i++) {
            if (i < first) eprintf(" %s=%s", argv[i], argv[i] + strlen(argv[i]) + 1);
            else eprintf(" %s", argv[i]);
        }
        eprintf("\n");
    }
    bool piped = false, keep = true;
    for (int i = 0; i < cmdc; i++) if (is_op(cmd[i]) && !(cmd[i] == op_bg && i == cmdc - 1)) piped = true;
    nest++;
    if (is_func(cmd[0]) && cmd[cmdc - 1] == op_bg) run_pipeline(cmd, cmdc);   // arka planda: alt kabukta
    else if (!piped && call_func(cmdc, cmd)) {}
    else if (piped) run_pipeline(cmd, cmdc);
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
        // && / || zincirinin son komutu başarısız: ERR tuzağı, set -e ise betik biter (koşul içinde değil)
        if (run && !blank && keep && last_status != 0 && last_status != 130 && (kind < 0 || kind == LIST_SEQ)
            && !cond_depth && !returning && !aborted && !negated && !err_handled) {
            run_trap(TRAP_ERR);
            err_handled = true;           // tuzağın kendi komutları bayrağı sıfırlamış olabilir
            if (errexit && !interactive) { exit_requested = true; keep = false; }
        }
        if (kind < 0 || !keep || aborted || returning) break;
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
struct stmts { char **v; int n, cap; bool want_pat; };   // want_pat: sıradaki ifade 'desen) ...' (case)

// Anahtar kelimeden sonra boşluk ya da yönlendirme gelebilir: "done<f", "fi>f", "done|say"
static bool kw_end(char c) { return c == '\0' || c == ' ' || c == '\t' || c == '<' || c == '>' || c == '|'; }

static bool is_kw(const char *s, const char *kw) {
    size_t l = strlen(kw);
    return !strncmp(s, kw, l) && kw_end(s[l]);
}

static const char *after_kw(const char *s) {
    while (!kw_end(*s)) s++;
    while (*s == ' ' || *s == '\t') s++;
    return s;
}

// "ad()", "ad() {", "function ad", "function ad {" ...: fonksiyon başlığıysa '{' sonrasının konumu, değilse -1.
// name: fonksiyon adı; brace: '{' bu ifadede mi
static int func_header(const char *s, char *name, size_t nsz, bool *brace) {
    const char *p = s;
    bool kw = is_kw(p, "function");
    if (kw) p = after_kw(p);
    size_t l = 0;
    while (var_char(p[l], l == 0)) l++;
    if (!l || l >= nsz) return -1;
    if (name) { memcpy(name, p, l); name[l] = '\0'; }
    p += l;
    while (*p == ' ' || *p == '\t') p++;
    if (p[0] == '(') {
        p++;
        while (*p == ' ' || *p == '\t') p++;
        if (*p++ != ')') return -1;
        while (*p == ' ' || *p == '\t') p++;
    } else if (!kw) return -1;
    *brace = *p == '{';
    if (*brace) { p++; while (*p == ' ' || *p == '\t') p++; }
    if (*p && !*brace) return -1;
    return (int)(p - s);
}

// Tırnak dışındaki ilk ')' (case deseninin sonu); yoksa -1
static long pat_end(const char *s) {
    char q = 0;
    for (const char *p = s; *p; p++) {
        if (q) { if (*p == q) q = 0; else if (q == '"' && *p == '\\' && p[1]) p++; continue; }
        if (*p == '\'' || *p == '"') q = *p;
        else if (*p == '\\' && p[1]) p++;
        else if (*p == ')') return p - s;
    }
    return -1;
}

static void st_push(struct stmts *st, char *c);

static void st_add(struct stmts *st, const char *s, size_t n) {
    while (n && (*s == ' ' || *s == '\t' || *s == '\r')) { s++; n--; }
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) n--;
    if (!n) return;
    char *c = malloc(n + 1);
    if (!c) return;
    memcpy(c, s, n);
    c[n] = '\0';
    // case: "desen) komut" -> "desen)" + "komut"
    if (st->want_pat && !is_kw(c, "esac")) {
        st->want_pat = false;
        long e = pat_end(c);
        if (e >= 0 && c[e + 1]) {
            st_add(st, c, (size_t)e + 1);
            st_add(st, c + e + 1, strlen(c + e + 1));
            free(c);
            return;
        }
        st_push(st, c);
        return;
    }
    if (!strcmp(c, ";;")) { st->want_pat = true; st_push(st, c); return; }
    // "case KELİME in desen) ..." -> "case KELİME in" + kalan; ardından desen beklenir
    if (is_kw(c, "case")) {
        const char *p = after_kw(c);
        char q = 0;
        for (; *p && (q || (*p != ' ' && *p != '\t')); p++) {
            if (q) { if (*p == q) q = 0; }
            else if (*p == '\'' || *p == '"') q = *p;
        }
        while (*p == ' ' || *p == '\t') p++;
        if (is_kw(p, "in")) {
            st->want_pat = true;
            const char *r = p + 2;
            while (*r == ' ' || *r == '\t') r++;
            if (*r) {
                st_add(st, c, (size_t)(p + 2 - c));
                st->want_pat = true;
                st_add(st, r, strlen(r));
                free(c);
                return;
            }
        }
        st_push(st, c);
        return;
    }
    // "{ komut" (grup) -> "{" + "komut"
    if (c[0] == '{' && (c[1] == ' ' || c[1] == '\t')) {
        st_add(st, c, 1);
        st_add(st, c + 1, strlen(c + 1));
        free(c);
        return;
    }
    // "ad() { komut" -> "ad() {" + "komut"
    bool brace;
    int fh = func_header(c, NULL, 64, &brace);
    if (fh > 0 && brace && c[fh]) {
        st_add(st, c, (size_t)fh);
        st_add(st, c + fh, strlen(c + fh));
        free(c);
        return;
    }
    free(c);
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
    char *c2 = malloc(n + 1);
    if (!c2) return;
    memcpy(c2, s, n);
    c2[n] = '\0';
    st_push(st, c2);
}

static void st_push(struct stmts *st, char *c) {
    if (st->n == st->cap) {
        int nc = st->cap ? st->cap * 2 : 32;
        char **nv = realloc(st->v, (size_t)nc * sizeof *nv);
        if (!nv) { free(c); return; }
        st->v = nv;
        st->cap = nc;
    }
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
        if (c == ';' && p[1] == ';') {                 // case maddesinin sonu
            st_add(st, start, (size_t)(p - start));
            st_add(st, p, 2);
            p++;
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

static long pipe_block(const char *s);

static bool opens_block(const char *s) {
    bool brace;
    if (pipe_block(s) >= 0) return true;                       // a | while ...
    return is_kw(s, "if") || is_kw(s, "for") || is_kw(s, "while") || is_kw(s, "until") || is_kw(s, "case")
        || is_kw(s, "{") || (func_header(s, NULL, 64, &brace) >= 0 && brace);
}
static bool closes_block(const char *s) { return is_kw(s, "fi") || is_kw(s, "done") || is_kw(s, "esac") || is_kw(s, "}"); }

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
    if (!run_line(s) || aborted || returning) return FLOW_EXIT;
    return FLOW_NEXT;
}

// ---- fonksiyonlar -----------------------------------------------------------------
// ad() { ... } tanımı gövdenin ifadelerini kopyalar; çağrı exec_block ile bu kabukta çalışır.
// $1.. $# $@ çağrının argümanlarıdır ($0 değişmez); return [n] fonksiyondan döner, local AD[=değer]
// değişkeni fonksiyon bitince eski hâline getirir.
#define MAX_FUNCS 32
#define FUNC_DEPTH 32
struct kfunc { char name[32]; char **body; int n; int busy; };
static struct kfunc funcs[MAX_FUNCS];
static int nfuncs, func_depth;
bool returning;

struct local_save { char name[32]; char *old; bool had; };
static struct local_save locals[64];
static int nlocals;

static struct kfunc *find_func(const char *name) {
    for (int i = 0; i < nfuncs; i++) if (!strcmp(funcs[i].name, name)) return &funcs[i];
    return NULL;
}

bool is_func(const char *name) { return find_func(name) != NULL; }

static void free_body(struct kfunc *f) {
    if (f->busy) return;                      // çalışırken yeniden tanımlandı: eski gövde sızar (nadir)
    for (int i = 0; i < f->n; i++) free(f->body[i]);
    free(f->body);
}

static bool define_func(const char *name, char **v, int n) {
    struct kfunc *f = find_func(name);
    if (!f) {
        if (nfuncs == MAX_FUNCS) { eprintf("kabuk: fonksiyon tablosu dolu (%d)\n", MAX_FUNCS); return false; }
        f = &funcs[nfuncs++];
        memset(f, 0, sizeof *f);
        snprintf(f->name, sizeof f->name, "%s", name);
    } else free_body(f);
    f->busy = 0;
    f->body = malloc((size_t)(n ? n : 1) * sizeof *f->body);
    f->n = 0;
    if (!f->body) return false;
    for (int i = 0; i < n; i++) {
        char *c = malloc(strlen(v[i]) + 1);
        if (!c) break;
        strcpy(c, v[i]);
        f->body[f->n++] = c;
    }
    return true;
}

bool unset_func(const char *name) {
    struct kfunc *f = find_func(name);
    if (!f) return false;
    free_body(f);
    *f = funcs[--nfuncs];
    return true;
}

void list_funcs(void) {
    for (int i = 0; i < nfuncs; i++) {
        printf("%s() {", funcs[i].name);
        for (int k = 0; k < funcs[i].n; k++) printf(" %s%s", funcs[i].body[k], strcmp(funcs[i].body[k], ";;") ? ";" : "");
        printf(" }\n");
    }
}

int cmd_return(int argc, char **argv) {
    if (!func_depth) { eprintf("return: sadece fonksiyon içinde\n"); return 2; }
    returning = true;
    return argc > 1 ? atoi(argv[1]) : last_status;
}

int cmd_local(int argc, char **argv) {
    if (!func_depth) { eprintf("local: sadece fonksiyon içinde\n"); return 2; }
    for (int i = 1; i < argc; i++) {
        char *eq = strchr(argv[i], '=');
        if (eq) *eq = '\0';
        if (!var_char(argv[i][0], true) || nlocals == 64) { eprintf("local: %s kullanılamaz\n", argv[i]); return 1; }
        struct local_save *l = &locals[nlocals++];
        snprintf(l->name, sizeof l->name, "%s", argv[i]);
        const char *old = var_get(argv[i]);
        l->had = old != NULL;
        l->old = NULL;
        if (old && (l->old = malloc(strlen(old) + 1))) strcpy(l->old, old);
        var_assign(argv[i], eq ? eq + 1 : "", false);
    }
    return 0;
}

static int exec_block(char **v, int from, int to);

// argv[0] bir fonksiyonsa çalıştırır ve true döner
bool call_func(int argc, char **argv) {
    struct kfunc *f = find_func(argv[0]);
    if (!f) return false;
    if (!strncmp(f->name, "_grup", 5)) {      // { ...; }: şeffaf (argümanlar, return, local dıştakinin)
        f->busy++;
        last_status = 0;
        exec_block(f->body, 0, f->n);
        f->busy--;
        return true;
    }
    if (func_depth >= FUNC_DEPTH) { eprintf("kabuk: %s: fonksiyonlar çok derin (en fazla %d)\n", f->name, FUNC_DEPTH); last_status = 2; return true; }
    // Argümanlar tokbuf'ta; gövde onu ezer: kopyala
    char **args = malloc((size_t)(argc + 1) * sizeof *args);
    if (!args) { last_status = 1; return true; }
    args[0] = posc > 0 ? posv[0] : "kabuk";
    int na = 1;
    for (int i = 1; i < argc; i++) {
        args[na] = malloc(strlen(argv[i]) + 1);
        if (args[na]) strcpy(args[na++], argv[i]);
    }
    args[na] = NULL;
    char **saved_posv = posv;
    int saved_posc = posc, saved_loop = loop_depth, base = nlocals;
    posv = args;
    posc = na;
    loop_depth = 0;
    func_depth++;
    f->busy++;
    last_status = 0;
    exec_block(f->body, 0, f->n);
    f->busy--;
    func_depth--;
    returning = false;
    loop_depth = saved_loop;
    posv = saved_posv;
    posc = saved_posc;
    while (nlocals > base) {                  // local değişkenleri geri yükle (ters sırada)
        struct local_save *l = &locals[--nlocals];
        if (l->had) var_assign(l->name, l->old ? l->old : "", false);
        else var_unset(l->name);
        free(l->old);
    }
    for (int i = 1; i < na; i++) free(args[i]);
    free(args);
    return true;
}

// Fonksiyonu ayrı bir kabuk sürecinde çalıştırmak için (boru hattının sonraki aşamaları, arka plan):
// tüm fonksiyon tanımlarını, dışa aktarılmamış kabuk değişkenlerini ve çağrıyı içeren geçici bir betik
// yazar; betik ilk iş kendini siler. path: betiğin yolu. false: yazılamadı.
static void put_quoted(char **w, char *end, const char *v) {
    char *p = *w;
    if (p < end) *p++ = '\'';
    for (; *v && p + 5 < end; v++) {
        if (*v == '\'') { memcpy(p, "'\\''", 4); p += 4; }       // ' -> '\''
        else *p++ = *v;
    }
    if (p < end) *p++ = '\'';
    *w = p;
}

bool func_script(int argc, char **argv, char *path, size_t psz) {
    static int serial;
    snprintf(path, psz, "/tmp/.kabuk_%ld_f%d.sh", getpid(), ++serial);
    size_t cap = 1024;
    for (int i = 0; i < nfuncs; i++) for (int k = 0; k < funcs[i].n; k++) cap += strlen(funcs[i].body[k]) + 2;
    for (int i = 0; i < nvars; i++) cap += strlen(vars[i].name) + strlen(vars[i].value) * 4 + 8;
    for (int i = 0; i < nfuncs; i++) cap += strlen(funcs[i].name) + 16;
    for (int i = 0; i < argc; i++) cap += strlen(argv[i]) * 4 + 4;
    char *b = malloc(cap), *w = b, *end = b + cap;
    if (!b) return false;
    w += snprintf(w, (size_t)(end - w), "rm %s\n", path);
    for (int i = 0; i < nvars; i++) {
        if (getenv(vars[i].name)) continue;                 // ortamdakiler zaten geçer
        w += snprintf(w, (size_t)(end - w), "%s=", vars[i].name);
        put_quoted(&w, end, vars[i].value);
        *w++ = '\n';
    }
    for (int i = 0; i < nfuncs; i++) {
        w += snprintf(w, (size_t)(end - w), "%s() {\n", funcs[i].name);
        for (int k = 0; k < funcs[i].n; k++) w += snprintf(w, (size_t)(end - w), "%s\n", funcs[i].body[k]);
        w += snprintf(w, (size_t)(end - w), "}\n");
    }
    w += snprintf(w, (size_t)(end - w), "%s", argv[0]);
    for (int i = 1; i < argc; i++) { *w++ = ' '; put_quoted(&w, end, argv[i]); }
    *w++ = '\n';
    long r = file_write(path, b, (size_t)(w - b), false);
    free(b);
    return r >= 0;
}

// "a | while ..." gibi: tırnak dışındaki son '|' sonrasında blok açan bir anahtar kelime varsa, '|'
// dahil önceki kısmın uzunluğu (blok metni s + dönüş değerinde başlar); yoksa -1
static long pipe_block(const char *s) {
    char q = 0;
    for (const char *p = s; *p; p++) {
        if (q) { if (*p == q) q = 0; else if (q == '"' && *p == '\\' && p[1]) p++; continue; }
        if (*p == '\'' || *p == '"') { q = *p; continue; }
        if (*p == '\\' && p[1]) { p++; continue; }
        if (*p == '$' && p[1] == '(') { size_t e = subst_end(p); if (e) { p += e; continue; } }
        if (*p == '|' && p[1] != '|' && (p == s || p[-1] != '|')) {
            const char *r = p + 1;
            while (*r == ' ' || *r == '\t') r++;
            if (is_kw(r, "while") || is_kw(r, "until") || is_kw(r, "for") || is_kw(r, "if") || is_kw(r, "case") || is_kw(r, "{"))
                return r - s;
        }
    }
    return -1;
}

// ---- case: kabuk desenleri (* ? [a-z] [!x]) -----------------------------------------
static const char *utf8_skip(const char *s) {
    s++;
    while ((*s & 0xC0) == 0x80) s++;
    return s;
}

static bool glob(const char *p, const char *s) {
    for (; *p; ) {
        if (*p == '*') {
            while (*p == '*') p++;
            if (!*p) return true;
            for (; *s; s = utf8_skip(s)) if (glob(p, s)) return true;
            return glob(p, s);
        }
        if (!*s) return false;
        if (*p == '?') { p = utf8_skip(p); s = utf8_skip(s); continue; }
        if (*p == '[') {
            const char *q = p + 1;
            bool neg = *q == '!' || *q == '^', hit = false;
            if (neg) q++;
            for (bool first = true; *q && (first || *q != ']'); first = false) {
                unsigned char a = (unsigned char)*q++, b = a;
                if (*q == '-' && q[1] && q[1] != ']') { b = (unsigned char)q[1]; q += 2; }
                if ((unsigned char)*s >= a && (unsigned char)*s <= b) hit = true;
            }
            if (*q == ']') {
                if (hit == neg) return false;
                p = q + 1;
                s = utf8_skip(s);
                continue;
            }
            // kapanmamış '[': düz karakter
        }
        if (*p == '\\' && p[1]) p++;
        if (*p != *s) return false;
        p++; s++;
    }
    return !*s;
}

// "a|b*)" maddesi kelimeyle eşleşiyor mu (desenlerde değişkenler açılır)
static bool case_match(const char *head, const char *word) {
    size_t l = strlen(head);
    char *h = malloc(l + 1);
    if (!h) return false;
    memcpy(h, head, l + 1);
    if (l && h[l - 1] == ')') h[--l] = '\0';
    char *p = h;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '(') p++;
    static char *tv[MAX_ARGS * 4];
    int tc = tokenize(p, tv);
    bool hit = false;
    for (int i = 0; i < tc && !hit; i++) if (tv[i] != op_pipe && glob(tv[i], word)) hit = true;
    if (tc == 0) hit = !*word;                // ""): boş kelime
    free(h);
    return hit;
}

static bool loop_interrupted(void) {
    if (!ctrl_c_pressed()) return false;
    while (key_ready()) read_key();
    printf("^C\n");
    aborted = true;
    last_status = 130;
    return true;
}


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
        if (aborted || exit_requested || returning) return FLOW_EXIT;
        const char *s = v[i];
        char fname[32];
        bool brace;
        if (func_header(s, fname, sizeof fname, &brace) >= 0) {
            int b = i + 1;
            if (!brace) {
                if (b >= to || !is_kw(v[b], "{")) return syntax("fonksiyon gövdesi '{' ile başlamalı: ad() { ...; }");
                b++;
            }
            int e = find_kw(v, b, to, "}", NULL);
            if (e < 0) return syntax("fonksiyon için '}' eksik");
            last_status = define_func(fname, v + b, e - b) ? 0 : 1;
            i = e + 1;
            continue;
        }
        // a | while ...; done [| b > dosya]: sağdaki blok isimsiz fonksiyon olur ve boru hattının bir
        // aşaması olarak (alt kabukta, girişi borudan) çalışır
        long bp = pipe_block(s);
        if (bp >= 0) {
            const char *rest = s + bp;
            int depth = 1, e = -1;
            for (int k = i + 1; k < to && e < 0; k++) {
                if (opens_block(v[k])) depth++;
                else if (closes_block(v[k]) && --depth == 0) e = k;
            }
            if (e < 0) return syntax("boru hattındaki blok kapanmamış");
            int nb = e - i + 2;
            char **body = malloc((size_t)nb * sizeof *body);
            char *head = malloc(strlen(rest) + 1), *close = malloc(strlen(v[e]) + 1);
            if (!body || !head || !close) { free(body); free(head); free(close); return FLOW_EXIT; }
            strcpy(head, rest);
            int m = 0;
            if (head[0] == '{' && head[1]) { head[1] = '\0'; body[m++] = head; body[m++] = (char *)after_kw(rest); }
            else body[m++] = head;
            for (int k = i + 1; k < e; k++) body[m++] = v[k];
            strcpy(close, v[e]);
            char *sp = close;
            while (!kw_end(*sp)) sp++;
            *sp = '\0';
            body[m++] = close;                          // "done | say" -> "done" (kalanı çağrıya)
            static int pipe_serial;
            char gname[32];
            snprintf(gname, sizeof gname, "_grupb%d", ++pipe_serial);
            const char *trail = after_kw(v[e]);
            size_t cl = (size_t)bp + strlen(gname) + strlen(trail) + 4;
            char *call = malloc(cl);
            int r = FLOW_NEXT;
            if (call && define_func(gname, body, m)) {
                memcpy(call, s, (size_t)bp);                     // "a | " + "_grupbN" + " | b" (%.*s yok)
                snprintf(call + bp, cl - (size_t)bp, " %s %s", gname, trail);
                r = run_simple(call);
                unset_func(gname);
            }
            pipe_serial--;
            free(call); free(body); free(head); free(close);
            if (r) return r;
            i = e + 1;
            continue;
        }
        // { komutlar; } [| ... > dosya]: isimsiz fonksiyon olarak tanımlanıp '}' satırındaki
        // yönlendirmelerle çağrılır (bu kabukta; boru hattındaysa ilk aşama da bu kabukta çalışır)
        if (is_kw(s, "{")) {
            int e = find_kw(v, i + 1, to, "}", NULL);
            if (e < 0) return syntax("'{' için '}' eksik");
            static int group_serial;
            char gname[32], *call;
            snprintf(gname, sizeof gname, "_grup%d", ++group_serial);
            const char *rest = after_kw(v[e]);
            if (!(call = malloc(strlen(gname) + strlen(rest) + 2))) return FLOW_EXIT;
            snprintf(call, strlen(gname) + strlen(rest) + 2, "%s %s", gname, rest);
            int r = FLOW_NEXT;
            if (define_func(gname, v + i + 1, e - i - 1)) {
                r = run_simple(call);                 // grup içindeki return dış fonksiyondan döner
                unset_func(gname);
            }
            free(call);
            group_serial--;
            if (r) return r;
            i = e + 1;
            continue;
        }
        // while/until/for/if/case ... done|fi|esac < giriş > çıkış | b: kapanışta yönlendirme ya da boru
        // varsa blok şeffaf isimsiz fonksiyon olur ve kapanışın kalanıyla çağrılır (girişi bu kabukta okur)
        if (is_kw(s, "while") || is_kw(s, "until") || is_kw(s, "for") || is_kw(s, "if") || is_kw(s, "case")) {
            int depth = 1, e = -1;
            for (int k = i + 1; k < to && e < 0; k++) {
                if (opens_block(v[k])) depth++;
                else if (closes_block(v[k]) && --depth == 0) e = k;
            }
            const char *trail = e < 0 ? "" : after_kw(v[e]);
            if (*trail) {
                int nb = e - i + 1;
                char **body = malloc((size_t)nb * sizeof *body);
                char *close = malloc(strlen(v[e]) + 1);
                static int redir_serial;
                char gname[32], *call = NULL;
                snprintf(gname, sizeof gname, "_grupy%d", ++redir_serial);
                size_t cl = strlen(gname) + strlen(trail) + 2;
                int r = FLOW_EXIT;
                if (body && close && (call = malloc(cl))) {
                    for (int k = i; k < e; k++) body[k - i] = v[k];
                    strcpy(close, v[e]);
                    char *sp = close;
                    while (!kw_end(*sp)) sp++;
                    *sp = '\0';
                    body[nb - 1] = close;                   // "done < f" -> "done"
                    snprintf(call, cl, "%s %s", gname, trail);
                    r = FLOW_NEXT;
                    if (define_func(gname, body, nb)) {
                        r = run_simple(call);
                        unset_func(gname);
                    }
                }
                redir_serial--;
                free(call); free(body); free(close);
                if (r) return r;
                i = e + 1;
                continue;
            }
        }
        if (is_kw(s, "case")) {
            int es = find_kw(v, i + 1, to, "esac", NULL);
            if (es < 0) return syntax("'case' için 'esac' eksik");
            static char *tv[MAX_ARGS * 4];
            int tc = tokenize(after_kw(s), tv);
            if (tc < 0) return syntax(tok_error);
            if (tc < 1 || strcmp(tv[tc - 1], "in")) return syntax("case KELİME in desen) ...;; esac");
            // Kelime (boşluklarla bölünmüş olabilir: birleştir) tokbuf'ta; maddeler onu ezer: kopyala
            size_t wl = 0;
            for (int k = 0; k < tc - 1; k++) wl += strlen(tv[k]) + 1;
            char *word = malloc(wl + 1);
            if (!word) return FLOW_EXIT;
            size_t wp = 0;
            for (int k = 0; k < tc - 1; k++) {
                if (k) word[wp++] = ' ';
                size_t l = strlen(tv[k]);
                memcpy(word + wp, tv[k], l);
                wp += l;
            }
            word[wp] = '\0';
            int p = i + 1, ret = FLOW_NEXT;
            bool done = false;
            last_status = 0;
            while (p < es && !ret) {
                size_t hl = strlen(v[p]);
                if (!hl || v[p][hl - 1] != ')') { free(word); return syntax("case: 'desen)' bekleniyor"); }
                int semi = find_kw(v, p + 1, es, ";;", NULL);
                if (semi < 0) semi = es;
                if (!done && case_match(v[p], word)) { done = true; ret = exec_block(v, p + 1, semi); }
                p = semi + 1;
            }
            free(word);
            if (ret) return ret;
            i = es + 1;
            continue;
        }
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
                cond_depth++;
                int r = run_simple(after_kw(v[c]));
                if (!r) r = exec_block(v, c + 1, th);
                cond_depth--;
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
                cond_depth++;
                int r = run_simple(after_kw(s));
                if (!r) r = exec_block(v, i + 1, dd);
                cond_depth--;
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
        if (is_kw(s, "then") || is_kw(s, "elif") || is_kw(s, "else") || is_kw(s, "fi") || is_kw(s, "do") || is_kw(s, "done")
            || is_kw(s, "esac") || is_kw(s, ";;") || is_kw(s, "{") || is_kw(s, "}")) {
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

// ---- burada belge: komut << SON ... SON ------------------------------------------
// Metin çalıştırılmadan önce taranır: tırnak dışındaki "<< SON" (ya da "<<- SON": gövdenin baştaki
// sekmeleri atılır) satırının ardından SON satırına kadarki satırlar gövdedir; işleç ve gövde
// "<<< \"gövde\"" olur (son satır sonunu <<< geri ekler). SON tırnaklıysa ('SON', "SON", \SON)
// gövde aynen (tek tırnakla), değilse $DEĞİŞKEN ve $( ) açılarak (çift tırnakla) verilir.
struct sbuf { char *b; size_t n, cap; };

static void sb_put(struct sbuf *o, const char *p, size_t n) {
    if (o->n + n + 1 > o->cap) {
        size_t nc = o->cap ? o->cap * 2 : 256;
        while (nc < o->n + n + 1) nc *= 2;
        char *nb = realloc(o->b, nc);
        if (!nb) return;
        o->b = nb;
        o->cap = nc;
    }
    memcpy(o->b + o->n, p, n);
    o->n += n;
    o->b[o->n] = '\0';
}

static void hd_encode(struct sbuf *o, const char *b, size_t n, bool literal) {
    if (n && b[n - 1] == '\n') n--;
    sb_put(o, literal ? "'" : "\"", 1);
    for (size_t i = 0; i < n; i++) {
        char c = b[i];
        if (literal) { if (c == '\'') sb_put(o, "'\\''", 4); else sb_put(o, &c, 1); continue; }
        if (c == '"') sb_put(o, "\\\"", 2);
        else if (c == '\\' && i + 1 < n && b[i + 1] == '"') { sb_put(o, "\\\\\\\"", 4); i++; }   // \" aynen kalır
        else if (c == '\\' && i + 1 < n && (b[i + 1] == '\\' || b[i + 1] == '$')) { sb_put(o, b + i, 2); i++; }
        else sb_put(o, &c, 1);
    }
    sb_put(o, literal ? "'" : "\"", 1);
}

#define HD_MAX 8

char *heredoc_fold(const char *t, int *open) {
    struct sbuf o = { 0 }, ln = { 0 };
    struct { char delim[64]; bool literal, strip; } hd[HD_MAX];
    int nhd = 0;
    char q = 0;
    *open = 0;
    sb_put(&o, "", 0);
    const char *p = t;
    for (;;) {
        char c = *p;
        if (!c || (c == '\n' && !q)) {
            // Satır bitti: belgelerin gövdelerini sonraki satırlardan topla, işaretlerin yerine koy
            struct sbuf body[HD_MAX] = { 0 };
            if (c) p++;
            for (int k = 0; k < nhd; k++) {
                bool found = false;
                size_t dl = strlen(hd[k].delim);
                while (*p) {
                    const char *e = strchr(p, '\n');
                    size_t l = e ? (size_t)(e - p) : strlen(p);
                    const char *s = p;
                    if (hd[k].strip) while (l && *s == '\t') { s++; l--; }
                    p = e ? e + 1 : s + l;
                    size_t cl = l && s[l - 1] == '\r' ? l - 1 : l;
                    if (cl == dl && !memcmp(s, hd[k].delim, dl)) { found = true; break; }
                    sb_put(&body[k], s, l);
                    sb_put(&body[k], "\n", 1);
                }
                if (!found) (*open)++;
            }
            for (size_t i = 0; i < ln.n; i++) {
                if (ln.b[i] == '\x01' && i + 1 < ln.n) {
                    int k = ln.b[++i] - '0';
                    hd_encode(&o, body[k].b ? body[k].b : "", body[k].n, hd[k].literal);
                } else sb_put(&o, ln.b + i, 1);
            }
            for (int k = 0; k < nhd; k++) free(body[k].b);
            ln.n = 0;
            if (!c) break;
            sb_put(&o, "\n", 1);
            nhd = 0;
            continue;
        }
        if (q == '\'') { if (c == '\'') q = 0; sb_put(&ln, p++, 1); continue; }
        if (q == '"') {
            if (c == '\\' && p[1]) { sb_put(&ln, p, 2); p += 2; continue; }
            if (c == '"') q = 0;
            sb_put(&ln, p++, 1);
            continue;
        }
        if (c == '\'' || c == '"') { q = c; sb_put(&ln, p++, 1); continue; }
        if (c == '\\' && p[1]) { sb_put(&ln, p, 2); p += 2; continue; }
        if (c == '$' && p[1] == '(') {
            size_t e = subst_end(p);
            if (e) { sb_put(&ln, p, e + 1); p += e + 1; continue; }
        }
        if (c == '#' && (p == t || p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n' || p[-1] == ';')) {
            while (*p && *p != '\n') sb_put(&ln, p++, 1);
            continue;
        }
        if (c == '<' && p[1] == '<' && p[2] == '<') { sb_put(&ln, p, 3); p += 3; continue; }
        if (c == '<' && p[1] == '<' && nhd < HD_MAX) {
            const char *x = p + 2;
            bool strip = *x == '-';
            if (strip) x++;
            while (*x == ' ' || *x == '\t') x++;
            char d[64];
            size_t dn = 0;
            bool literal = false;
            char dq = 0;
            for (; *x && (dq || !(*x == ' ' || *x == '\t' || *x == '\n' || *x == ';' || *x == '|' || *x == '&' || *x == '<' || *x == '>' || *x == ')')); x++) {
                if (dq) { if (*x == dq) dq = 0; else if (dn < sizeof d - 1) d[dn++] = *x; continue; }
                if (*x == '\'' || *x == '"') { dq = *x; literal = true; continue; }
                if (*x == '\\' && x[1]) { literal = true; x++; }
                if (dn < sizeof d - 1) d[dn++] = *x;
            }
            if (dn && !dq) {
                d[dn] = '\0';
                memcpy(hd[nhd].delim, d, dn + 1);
                hd[nhd].literal = literal;
                hd[nhd].strip = strip;
                char mark[8] = { '<', '<', '<', ' ', '\x01', (char)('0' + nhd), ' ', 0 };
                sb_put(&ln, mark, 7);
                nhd++;
                p = x;
                continue;
            }
        }
        sb_put(&ln, p++, 1);
    }
    free(ln.b);
    return o.b;
}

// Etkileşimli kabuk için: metinde kapanmamış blok (if/for/while/until/case/{) var mı
bool open_blocks(const char *text) {
    struct stmts st = { 0 };
    bool open = false;
    if (st_split(text, &st) && st.n) {
        int d = 0;
        bool bad = false;
        for (int i = 0; i < st.n && !bad; i++) {
            if (opens_block(st.v[i])) d++;
            else if (closes_block(st.v[i]) && --d < 0) bad = true;      // fazla kapanış: hata çalışınca görünsün
        }
        bool brace;
        int fh = func_header(st.v[st.n - 1], NULL, 64, &brace);
        open = !bad && (d > 0 || (fh >= 0 && !brace));                 // "ad()" sonrası '{' bekleniyor
    }
    st_free(&st);
    return open;
}

// Metni (satır ya da betik) çalıştırır
void run_text(const char *text) {
    int hd_open;
    char *folded = heredoc_fold(text, &hd_open);
    if (!folded) { eprintf("kabuk: bellek yetmedi\n"); last_status = 1; return; }
    if (hd_open) { color(RENK_KIRMIZI); eprintf("kabuk: << belgesinin sonlandırıcı satırı yok (dosya sonuna kadar alındı)\n"); color(RENK_NORMAL); }
    text = folded;
    struct stmts st = { 0 };
    if (!st_split(text, &st)) {
        free(folded);
        st_free(&st);
        syntax("';' öncesinde komut yok");
        return;
    }
    int saved_depth = loop_depth;
    loop_depth = 0;
    exec_block(st.v, 0, st.n);
    loop_depth = saved_depth;
    st_free(&st);
    free(folded);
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

