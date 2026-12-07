// kabuk: kabuğun kendi komutları, program başlatma ve yardım.
#include "kabuk.h"

// ---- dosya komutları -------------------------------------------------------------

void print_padded(const char *s, const char *suffix, size_t width) {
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
    if (argc < 2) {
        if (stdin_is_tty()) { eprintf("Kullanım: cat dosya (ya da girişi borudan: komut | cat, cat << SON)\n"); return; }
        char b[1024];
        long n;
        while ((n = read_stdin(b, sizeof b)) > 0)          // girişi aynen çıkışa
            if (write(b, (size_t)n) < 0) return;
        return;
    }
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

// ---- printf --------------------------------------------------------------------

struct pbuf { char b[1024]; size_t n; };

static void pb_put(struct pbuf *o, const char *s, size_t n) {
    while (n) {
        if (o->n == sizeof o->b) { write(o->b, o->n); o->n = 0; }
        size_t k = sizeof o->b - o->n < n ? sizeof o->b - o->n : n;
        memcpy(o->b + o->n, s, k);
        o->n += k; s += k; n -= k;
    }
}

static void pb_pad(struct pbuf *o, size_t fill) { while (fill--) pb_put(o, " ", 1); }

// \n \t \\ ... kaçışı; *s kaçıştan sonraki karaktere ilerler. \c: çıktıyı bitir (-1).
static int printf_escape(const char **s) {
    char c = *(*s)++;
    switch (c) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case 'a': return '\a';
    case 'e': return 033;
    case '\\': return '\\';
    case 'c': return -1;
    case '0': {
        int v = 0;
        for (int i = 0; i < 3 && **s >= '0' && **s <= '7'; i++) v = v * 8 + (*(*s)++ - '0');
        return v;
    }
    case '\0': (*s)--; return '\\';
    default: (*s)--; return '\\';
    }
}

static bool printf_number(const char *a, long *v) {
    const char *p = a;
    bool neg = false;
    if (*p == '+' || *p == '-') neg = *p++ == '-';
    long r = 0;
    if (*p == '\'' || *p == '"') { *v = (unsigned char)p[1]; return true; }  // 'a → karakter kodu
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X') && p[2]) {
        for (p += 2; *p; p++) {
            int d = *p >= '0' && *p <= '9' ? *p - '0' : (*p | 32) >= 'a' && (*p | 32) <= 'f' ? (*p | 32) - 'a' + 10 : -1;
            if (d < 0) return false;
            r = r * 16 + d;
        }
    } else {
        if (!*p) return false;
        for (; *p; p++) { if (*p < '0' || *p > '9') return false; r = r * 10 + (*p - '0'); }
    }
    *v = neg ? -r : r;
    return true;
}

static int cmd_printf(int argc, char **argv) {
    if (argc < 2) { eprintf("Kullanım: printf biçim [değer...]  (%%s %%d %%x %%c %%%%, \\n \\t)\n"); return 2; }
    const char *fmt = argv[1];
    int ai = 2, status = 0;
    struct pbuf o = { .n = 0 };
    bool stop = false;
    do {
        int used = ai;
        for (const char *f = fmt; *f && !stop; ) {
            if (*f == '\\') {
                f++;
                int c = printf_escape(&f);
                if (c < 0) { stop = true; break; }
                char ch = (char)c; pb_put(&o, &ch, 1);
                continue;
            }
            if (*f != '%') {
                const char *e = f;
                while (*e && *e != '%' && *e != '\\') e++;
                pb_put(&o, f, (size_t)(e - f)); f = e;
                continue;
            }
            const char *spec = f++;
            if (*f == '%') { pb_put(&o, "%", 1); f++; continue; }
            bool left = false, zero = false, plus = false;
            for (;; f++) {
                if (*f == '-') left = true; else if (*f == '0') zero = true; else if (*f == '+') plus = true;
                else break;
            }
            int width = 0, prec = -1;
            if (*f == '*') { f++; width = ai < argc ? atoi(argv[ai++]) : 0; if (width < 0) { left = true; width = -width; } }
            else while (*f >= '0' && *f <= '9') width = width * 10 + (*f++ - '0');
            if (*f == '.') {
                f++; prec = 0;
                if (*f == '*') { f++; prec = ai < argc ? atoi(argv[ai++]) : 0; }
                else while (*f >= '0' && *f <= '9') prec = prec * 10 + (*f++ - '0');
            }
            char conv = *f;
            if (!conv) { pb_put(&o, spec, (size_t)(f - spec)); break; }
            f++;
            const char *arg = ai < argc ? argv[ai++] : NULL;
            if (conv == 's' || conv == 'c' || conv == 'b') {
                const char *s = arg ? arg : "";
                char tmp[LINE_MAX + 1];
                if (conv == 'b') {          // %b: değerdeki kaçışları da işle
                    size_t n = 0;
                    for (const char *p = s; *p && n < LINE_MAX; ) {
                        if (*p == '\\') { p++; int c = printf_escape(&p); if (c < 0) { stop = true; break; } tmp[n++] = (char)c; }
                        else tmp[n++] = *p++;
                    }
                    tmp[n] = '\0'; s = tmp;
                }
                size_t len = strlen(s);
                if (conv == 'c') { len = 1; while (len < strlen(s) && ((unsigned char)s[len] & 0xC0) == 0x80) len++; if (!*s) len = 0; }
                else if (prec >= 0) {       // en fazla prec karakter (UTF-8 bütün kalır)
                    size_t i = 0; int k = 0;
                    while (s[i] && k < prec) { i++; while (((unsigned char)s[i] & 0xC0) == 0x80) i++; k++; }
                    len = i;
                }
                size_t chars = 0;
                for (size_t i = 0; i < len; i++) if (((unsigned char)s[i] & 0xC0) != 0x80) chars++;
                size_t fill = (size_t)width > chars ? (size_t)width - chars : 0;
                if (!left) pb_pad(&o, fill);
                pb_put(&o, s, len);
                if (left) pb_pad(&o, fill);
            } else if (conv == 'd' || conv == 'i' || conv == 'u' || conv == 'x' || conv == 'X' || conv == 'o') {
                long v = 0;
                if (arg && !printf_number(arg, &v)) {
                    eprintf("printf: geçersiz sayı: %s\n", arg);
                    status = 1;
                }
                char sub[32], out[96];
                if (conv == 'o') {          // biçimlendiricide %o yok: elle
                    char t[24]; int n = 0; unsigned long u = (unsigned long)v;
                    do { t[n++] = (char)('0' + u % 8); u /= 8; } while (u);
                    for (int i = 0; i < n / 2; i++) { char c = t[i]; t[i] = t[n - 1 - i]; t[n - 1 - i] = c; }
                    t[n] = '\0';
                    snprintf(sub, sizeof sub, "%%%s%s%ds", left ? "-" : "", zero && !left ? "0" : "", width);
                    snprintf(out, sizeof out, sub, t);
                } else {
                    char num[40];
                    snprintf(num, sizeof num, conv == 'x' ? "%lx" : conv == 'X' ? "%lX" : conv == 'u' ? "%lu" : "%ld", v);
                    if (plus && v >= 0 && (conv == 'd' || conv == 'i')) { memmove(num + 1, num, strlen(num) + 1); num[0] = '+'; }
                    if (prec >= 0) {        // en az prec basamak
                        bool sign = num[0] == '-' || num[0] == '+';
                        int digits = (int)strlen(num) - sign;
                        if (digits < prec && prec < 30) {
                            int add = prec - digits;
                            memmove(num + sign + add, num + sign, strlen(num + sign) + 1);
                            memset(num + sign, '0', (size_t)add);
                        }
                        zero = false;
                    }
                    int nl = (int)strlen(num);
                    int fill = width > nl ? width - nl : 0;
                    size_t k = 0;
                    if (left) { memcpy(out, num, (size_t)nl); k = (size_t)nl; while (fill-- > 0 && k < sizeof out - 1) out[k++] = ' '; }
                    else if (zero) {
                        size_t sgn = num[0] == '-' || num[0] == '+';
                        if (sgn) out[k++] = num[0];
                        while (fill-- > 0 && k < sizeof out - 1) out[k++] = '0';
                        memcpy(out + k, num + sgn, (size_t)nl - sgn); k += (size_t)nl - sgn;
                    } else { while (fill-- > 0 && k < sizeof out - 1) out[k++] = ' '; memcpy(out + k, num, (size_t)nl); k += (size_t)nl; }
                    out[k] = '\0';
                }
                pb_put(&o, out, strlen(out));
            } else {
                eprintf("printf: bilinmeyen biçim: %%%c\n", conv);
                if (arg) ai--;
                status = 1;
                stop = true;
            }
        }
        if (ai == used) break;              // biçim değer tüketmediyse tekrarlama
    } while (ai < argc && !stop);
    if (o.n) write(o.b, o.n);
    return status;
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

// ---- read: standart girişten bir satır ---------------------------------------------
// read [-r] [-p istem] [AD...]: satırı boşluklardan böler, son ada kalanı verir (ad yoksa REPLY).
// Giriş klavyeyse satır düzenleyiciyle okunur; pipe ise bayt bayt (sonrasını çocuklara bırakmak için).
// -r yoksa \\x -> x ve sondaki \\ satırı birleştirir. Çıkış: 0, EOF'ta (hiç veri yoksa) 1, Ctrl+C 130.
int cmd_read(int argc, char **argv) {
    bool raw = false;
    const char *pr = NULL;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "-r")) raw = true;
        else if (!strcmp(argv[i], "-p") && i + 1 < argc) pr = argv[++i];
        else { eprintf("Kullanım: read [-r] [-p istem] [AD...]\n"); return 2; }
    }
    char *names[MAX_ARGS];
    int nn = 0;
    for (; i < argc && nn < MAX_ARGS; i++) {
        if (!var_char(argv[i][0], true)) { eprintf("read: geçersiz ad: %s\n", argv[i]); return 2; }
        names[nn++] = argv[i];
    }
    char nbuf[MAX_ARGS][32];                     // adlar tokbuf'ta: okuma sırasında ezilmesin
    for (int k = 0; k < nn; k++) { snprintf(nbuf[k], 32, "%s", names[k]); names[k] = nbuf[k]; }
    if (!nn) { names[0] = "REPLY"; nn = 1; }

    static char buf[4096];
    size_t len = 0;
    bool got = false, eof = false;
    if (stdin_is_tty()) {
        for (;;) {
            if (pr) printf("%s", pr);
            if (!read_line()) { aborted = true; return 130; }
            got = true;
            size_t l = line_len < sizeof buf - 1 - len ? line_len : sizeof buf - 1 - len;
            memcpy(buf + len, line, l);
            len += l;
            if (raw || !len || buf[len - 1] != '\\') break;
            len--;                               // \ + Enter: devam satırı
            pr = "> ";
        }
    } else {
        for (;;) {
            char ch;
            long r = read(-1, &ch, 1, false);
            if (r <= 0) { eof = true; break; }
            got = true;
            if (ch == '\n') {
                if (!raw && len && buf[len - 1] == '\\') { len--; continue; }
                break;
            }
            if (ch != '\r' && len < sizeof buf - 1) buf[len++] = ch;
        }
    }
    buf[len] = '\0';
    // \x -> x
    if (!raw) {
        size_t w = 0;
        for (size_t r = 0; r < len; r++) {
            if (buf[r] == '\\' && r + 1 < len) r++;
            buf[w++] = buf[r];
        }
        buf[w] = '\0';
    }
    // Böl: baştaki/sondaki boşluklar atılır; son ad satırın kalanını alır
    char *p = buf;
    for (int k = 0; k < nn; k++) {
        while (*p == ' ' || *p == '\t') p++;
        char *e = p;
        if (k < nn - 1) while (*e && *e != ' ' && *e != '\t') e++;
        else {
            e = p + strlen(p);
            while (e > p && (e[-1] == ' ' || e[-1] == '\t')) e--;
        }
        char save = *e;
        *e = '\0';
        var_assign(names[k], p, false);
        *e = save;
        p = *e ? e + (k < nn - 1) : e;
    }
    return got || !eof ? 0 : 1;
}

// ---- süreçler -------------------------------------------------------------------

static void cmd_ps(void) {
    static const char *states[] = { "hazır", "çalışıyor", "uyuyor", "bitti", "askıda" };
    struct anka_task t[48];
    long n = ps(t, 48);
    color(RENK_SOLUK);
    printf("  %-4s %-12s %-6s %-10s %10s %9s\n", "ID", "AD", "MOD", "DURUM", "CPU (ms)", "BELLEK");
    color(RENK_NORMAL);
    for (long i = 0; i < n; i++) {
        printf("  %-4lu %-12s %-6s ", t[i].id, t[i].name, t[i].is_user ? "ring3" : "kernel");
        print_padded(t[i].state < 5 ? states[t[i].state] : "?", "", 10);
        printf(" %10lu", t[i].cpu_ms);
        if (t[i].mem_kb) printf(" %6lu KB\n", t[i].mem_kb);
        else printf("         -\n");
    }
    printf("  %ld görev\n", n);
}

// Arka plan işi kaydet; iş numarası ya da yer yoksa -1 (programlar yine çalışır, wait #no ile beklenebilir)
int add_job(long pid, const long *rest, int nrest, const char *name) {
    for (int i = 0; i < MAX_JOBS; i++) {
        if (jobs[i].used) continue;
        struct job *j = &jobs[i];
        memset(j, 0, sizeof *j);
        j->pid = pid;
        j->num = ++job_serial;
        j->used = true;
        for (int k = 0; k < nrest && k < JOB_PIDS; k++) if (rest[k] > 0) j->rest[j->nrest++] = rest[k];
        snprintf(j->name, sizeof j->name, "%s", name);
        return j->num;
    }
    return -1;
}

// İşin programlarını topla (block: bitmelerini bekle). Hepsi bittiyse true; j->code ana programın çıkış kodu
static bool reap_job(struct job *j, bool block) {
    for (int k = 0; k < j->nrest; ) {
        long r = wait_pid(j->rest[k], block);
        if (r == E_CALISIYOR) { k++; continue; }
        j->rest[k] = j->rest[--j->nrest];
    }
    if (!j->main_done) {
        long r = wait_pid(j->pid, block);
        if (r != E_CALISIYOR) { j->main_done = true; j->code = r; }
    }
    return j->main_done && !j->nrest;
}

void check_jobs(void) {
    for (int i = 0; i < MAX_JOBS; i++) {
        if (!jobs[i].used || !reap_job(&jobs[i], false)) continue;
        color(RENK_SOLUK);
        printf("[iş %d] bitti: %s (#%ld, çıkış kodu %ld)\n", jobs[i].num, jobs[i].name, jobs[i].pid, jobs[i].code);
        color(RENK_NORMAL);
        jobs[i].used = false;
    }
}

// wait: tüm arka plan işlerini, wait <no>: o programı bekle (kaydı toplanır; $? = çıkış kodu)
static void cmd_wait(int argc, char **argv) {
    if (argc < 2) {
        for (int i = 0; i < MAX_JOBS; i++)
            if (jobs[i].used) { reap_job(&jobs[i], true); last_status = (int)jobs[i].code; jobs[i].used = false; }
        return;
    }
    for (int a = 1; a < argc; a++) {
        long pid = atoi(argv[a][0] == '#' ? argv[a] + 1 : argv[a]);
        struct job *j = NULL;
        for (int i = 0; i < MAX_JOBS; i++) if (jobs[i].used && jobs[i].pid == pid) j = &jobs[i];
        if (j) { reap_job(j, true); j->used = false; last_status = (int)j->code; continue; }
        long code = wait_pid(pid, true);
        last_status = code == E_COCUK_YOK ? 127 : (int)code;
        if (code == E_COCUK_YOK) eprintf("wait: #%s bu kabuğun programı değil\n", argv[a]);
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
int exec_argv(const char *path, char **argv, int argc, char **out, const char **exec_path) {
    char h[4];
    long n = file_read(path, h, 4);
    if (n == 4 && !memcmp(h, "\x7f" "ELF", 4)) {
        for (int i = 0; i < argc; i++) out[i] = argv[i];
        *exec_path = path;
        return argc;
    }
    if (argc >= MAX_ARGS) {             // betik: "kabuk <dosya>" bir yer daha kaplar
        eprintf("kabuk: %s: betiğe en fazla %d argüman verilebilir\n", argv[0], MAX_ARGS - 2);
        return -1;
    }
    out[0] = "kabuk";
    out[1] = (char *)path;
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
    if (xargc < 0) { last_status = 2; return true; }
    long pid = spawn(xpath, xargv, xargc);
    if (pid < 0) { error(argv[0], "başlatılamadı", pid); last_status = 126; return true; }
    last_status = 0;
    if (background) {
        last_bg_pid = pid;
        int num = add_job(pid, NULL, 0, argv[0]);
        if (num < 0) { eprintf("Çok fazla arka plan işi; bu iş izlenmeden çalışacak (wait #%ld ile beklenebilir)\n", pid); return true; }
        if (interactive) { color(RENK_SOLUK); printf("[iş %d] #%ld arka planda\n", num, pid); color(RENK_NORMAL); }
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

const char *builtins[][2] = {
    { "help",    "bu yardım" },
    { "ls",      "dizin içeriği: ls [yol]" },
    { "cd",      "dizin değiştir: cd [yol]" },
    { "pwd",     "bulunduğun dizin" },
    { "cat",     "dosya içeriği" },
    { "tree",    "dizin ağacı" },
    { "echo",    "yaz: echo metin [> dosya | >> dosya]" },
    { "printf",  "biçimli yaz: printf \"%-8s %3d\\n\" ad sayı ... (%s %d %x %c %b, \\n \\t)" },
    { "mkdir",   "dizin oluştur: mkdir [-p] yol" },
    { "touch",   "boş dosya" },
    { "cp",      "kopyala: cp kaynak hedef" },
    { "rm",      "sil: rm [-r] yol" },
    { "ps",      "görevler" },
    { "kill",    "görevi durdur: kill <id>" },
    { "wait",    "arka plan işini bekle: wait [no] ($! son başlatılan)" },
    { "jobs",    "arka plan işleri (program & ile başlatılır)" },
    { "|  >  >>", "boru ve yönlendirme: ls /bin | bul a > liste.txt (kabuk komutları da: ... | cat)" },
    { "<",       "girişi dosyadan: say < not.txt, while read s; do ...; done < liste.txt" },
    { "<< SON",  "burada belge: sonraki satırlar SON satırına kadar giriş olur ('SON': $ açılmaz, <<-: baştaki sekmeler atılır)" },
    { "<<<",     "metin girişi: read a b <<< \"$satir\", say <<< 'bir iki'" },
    { "2>  2>&1", "hata çıktısı: cat yok 2> hata.txt, komut > log 2>&1" },
    { "\"..\" '..'", "tırnak: cat \"/ev/a (2)/not.txt\" (boşluklu adlar)" },
    { "Tab",     "tamamla: komut ve dosya adları (iki seçenek varsa listeler)" },
    { "Oklar",   "← → Home End ile satırda gezin; Del sil, Ctrl+U/K başa/sona kadar sil, ↑ ↓ geçmiş" },
    { "; && ||", "zincir: a ; b (sırayla), a && b (a başarılıysa), a || b (a başarısızsa)" },
    { "AD=değer", "değişken: A=5; echo $A ${A}; $? son çıkış kodu, ~ = $EV; set, unset AD" },
    { "set",     "değişkenleri listele; set -e (betikte komut başarısız olunca dur), set -x (komutları yaz), +e +x kapatır" },
    { "time",    "süre ölç: time komut ... (boru hattı dahil; sonuç standart hataya)" },
    { "trap",    "tuzak: trap 'komut' EXIT (betik biterken), ERR (komut başarısız), INT (Ctrl+C); trap - EXIT" },
    { "export",  "ortama koy (programlar görür): export AD=değer; A=1 program (sadece o komuta)" },
    { "unset",   "değişkeni sil: unset AD" },
    { ".kabukrc", "/ev/.kabukrc açılışta çalışır (değişkenler, cd ...)" },
    { "if",      "if [ -d /ev ]; then ...; elif ...; else ...; fi" },
    { "for",     "for x in a b $L; do ...; done; while/until koşul; do ...; done; break, continue" },
    { "case",    "case $x in a|b) ...;; *.txt) ...;; *) ...;; esac (desen: * ? [a-z] [!x])" },
    { "read",    "satır oku: read [-r] [-p istem] a b (son ada kalan); cat f | while read s; do ...; done" },
    { "ad()",    "fonksiyon: selam() { echo merhaba $1; }; selam dünya; return n, local AD=değer, unset -f ad" },
    { "test",    "[ -e/-f/-d yol ], [ -z/-n s ], [ a = b ], [ 5 -lt 7 ] (-eq -ne -le -gt -ge), ! ile değil" },
    { "$(..)",   "komut çıktısı: n=$(ls | say), for f in $(ls /ev); do ...; done" },
    { "$((..))", "aritmetik: i=$((i + 1)), $(( (2+3)*4 % 7 )), karşılaştırma 1/0" },
    { "Betik",   "kabuk dosya.sh a b ($0 $1 $# $@, shift, exit n) ya da doğrudan: /ev/b.sh; kabuk -c 'komut'" },
    { "source",  "dosyayı bu kabukta çalıştır: source dosya (ya da . dosya)" },
    { "history", "komut geçmişi (Ctrl+R ile ara; history -c siler)" },
    { "exit",    "kabuktan çık (kernel yeniden başlatır)" },
};
const size_t num_builtins = sizeof builtins / sizeof builtins[0];

static void cmd_help(void) {
    color(RENK_TURUNCU); printf("Kabuk komutları (ring 3)\n"); color(RENK_NORMAL);
    for (size_t i = 0; i < num_builtins; i++) {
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
        for (size_t i = 0; i < num_builtins; i++) if (!strcmp(p, builtins[i][0])) dup = true;
        if (!dup) {
            color(RENK_MAVI); printf("  %-9s", p); color(RENK_NORMAL);
            printf("%s\n", tab + 1);
        }
        p = nl + 1;
    }
}

// ---- çalıştırma ------------------------------------------------------------------

// Arama sırası: /bin (sistem), /programlar (kur ile kurulanlar; diske kaydedilir)
const char *const prog_dirs[NUM_PROG_DIRS] = { "/bin", "/programlar" };

bool program_path(const char *name, char *path, size_t size) {
    struct anka_stat st;
    if (strchr(name, '/')) {
        snprintf(path, size, "%s", name);
        return stat(path, &st) == 0 && !st.type;
    }
    for (int i = 0; i < NUM_PROG_DIRS; i++) {
        snprintf(path, size, "%s/%s", prog_dirs[i], name);
        if (stat(path, &st) == 0 && !st.type) return true;
    }
    return false;
}

// Kabuk komutu ya da çekirdek komutu çalıştırır; ikisi de değilse false

bool execute(int argc, char **argv) {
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

bool run_internal(int argc, char **argv) {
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
    else if (!strcmp(c, "set") && argc > 1) {
        // set -e / +e (betikte hata olunca dur), -x / +x (komutları yaz), -o (seçenekleri göster)
        for (int i = 1; i < argc; i++) {
            const char *a = argv[i];
            if (!strcmp(a, "-o") || !strcmp(a, "+o")) {
                printf("errexit  %s\nxtrace   %s\n", errexit ? "açık (-e)" : "kapalı", xtrace ? "açık (-x)" : "kapalı");
                continue;
            }
            if ((a[0] != '-' && a[0] != '+') || !a[1]) { eprintf("Kullanım: set [-e|+e] [-x|+x] [-o]\n"); last_status = 2; break; }
            for (const char *f = a + 1; *f; f++) {
                if (*f == 'e') errexit = a[0] == '-';
                else if (*f == 'x') xtrace = a[0] == '-';
                else { eprintf("set: -%c: bilinmeyen seçenek (-e, -x)\n", *f); last_status = 2; }
            }
        }
    }
    else if (!strcmp(c, "trap")) last_status = cmd_trap(argc, argv);
    else if (!strcmp(c, "set")) {
        for (int i = 0; i < nvars; i++) printf("%s%s=%s\n", getenv(vars[i].name) ? "export " : "", vars[i].name, vars[i].value);
        list_funcs();
    }
    else if (!strcmp(c, "unset")) {
        bool f = argc > 1 && !strcmp(argv[1], "-f");
        for (int i = f ? 2 : 1; i < argc; i++) {
            if (f) { if (!unset_func(argv[i])) { eprintf("unset: %s diye bir fonksiyon yok\n", argv[i]); last_status = 1; } }
            else var_unset(argv[i]);
        }
    }
    else if (!strcmp(c, "read")) last_status = cmd_read(argc, argv);
    else if (!strcmp(c, "return")) last_status = cmd_return(argc, argv);
    else if (!strcmp(c, "local")) last_status = cmd_local(argc, argv);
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
    else if (!strcmp(c, "printf")) last_status = cmd_printf(argc, argv);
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
    else if (!strcmp(c, "wait")) cmd_wait(argc, argv);
    else if (!strcmp(c, "history")) {
        if (argc > 1 && (!strcmp(argv[1], "-c") || !strcmp(argv[1], "temizle"))) clear_history();
        else for (int i = 0; i < hist_count; i++) printf("%3d  %s\n", i + 1, history[i]);
    }
    else {
        long r = kcmd(argv, argc);
        if (r == E_KOMUT_YOK) return false;
        if (r < 0) last_status = 1;
    }
    return true;
}

