// kabuk: satır düzenleme, komut geçmişi ve Tab tamamlama.
#include "kabuk.h"

// ---- satır okuma ---------------------------------------------------------------

void prompt(void) {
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

// ---- Ctrl+R: geçmişte geriye doğru arama ------------------------------------------
// Ekranda "(geçmişte ara) 'sorgu': eşleşme" gösterilir; yazdıkça daralır, Ctrl+R daha eskisini bulur.
// Enter: eşleşmeyi çalıştır. Esc / oklar / Ctrl+A,E,B,F: eşleşmeyi düzenlemek için satıra koy.
// Ctrl+C: vazgeç. Dönüş: 1 çalıştır, 0 düzenlemeye dön, -1 iptal.
static size_t search_shown;             // ekrana yazılmış karakter (silmek için)

static void search_draw(const char *q, int idx, bool failed) {
    for (size_t i = 0; i < search_shown; i++) write("\b", 1);
    char b[LINE_MAX + 96];
    int n = snprintf(b, sizeof b, "(geçmişte ara%s) '%s': %s", failed ? ", yok" : "", q, idx >= 0 ? history[idx] : "");
    if (n > (int)sizeof b - 1) n = (int)sizeof b - 1;
    write(b, (size_t)n);
    search_shown = utf8_len(b);
}

static int find_hist(const char *q, int before) {
    if (!*q) return -1;
    for (int i = before - 1; i >= 0; i--) if (strstr(history[i], q)) return i;
    return -1;
}

static int reverse_search(void) {
    char q[64] = "";
    size_t ql = 0;
    int idx = -1;
    bool failed = false;
    erase_line();
    search_shown = 0;
    search_draw(q, idx, failed);
    for (;;) {
        uint32_t k = read_key();
        if (k == 18) {                              // Ctrl+R: daha eski eşleşme
            int j = find_hist(q, idx >= 0 ? idx : hist_count);
            if (j >= 0) idx = j;
            failed = j < 0 && *q;
        } else if (k == '\b') {
            if (ql) {
                do ql--; while (ql > 0 && ((unsigned char)q[ql] & 0xC0) == 0x80);
                q[ql] = 0;
                idx = find_hist(q, hist_count);
                failed = idx < 0 && *q;
            }
        } else if (k >= 32 && k < 0xE000 && k != 127) {
            char enc[4];
            int n = utf8_encode(k, enc);
            if (ql + (size_t)n < sizeof q) {
                memcpy(q + ql, enc, (size_t)n);
                ql += (size_t)n;
                q[ql] = 0;
                // Mevcut eşleşme hâlâ uyuyorsa yerinde kal (bash gibi), yoksa baştan ara
                if (!(idx >= 0 && strstr(history[idx], q))) idx = find_hist(q, hist_count);
                failed = idx < 0;
            }
        } else {
            for (size_t i = 0; i < search_shown; i++) write("\b", 1);
            search_shown = 0;
            if (k == 3) { ctrl_c_pressed(); printf("^C\n"); line_len = line_pos = 0; line[0] = 0; return -1; }
            line_len = line_pos = 0;
            line[0] = 0;
            set_line(idx >= 0 ? history[idx] : "");
            return k == '\n' ? 1 : 0;
        }
        search_draw(q, idx, failed);
    }
}

// false: Ctrl+C ile iptal
bool read_line(void) {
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
        } else if (k == 22) {                       // Ctrl+V: sistem panosunu yapıştır (satır sonları boşluk olur)
            size_t n;
            char *c = clip_get(&n);
            if (c) {
                while (n && (c[n - 1] == '\n' || c[n - 1] == '\r')) n--;
                for (size_t i = 0; i < n; i++) if (c[i] == '\n' || c[i] == '\r' || c[i] == '\t') c[i] = ' ';
                if (line_len + n < sizeof line - 1) insert_text(c, n);
                free(c);
            }
        } else if (k == '\t') {
            complete();
        } else if (k == 12) {                       // Ctrl+L
            char *a[] = { "clear" };
            kcmd(a, 1);
            prompt();
            write(line, line_len);
            cursor_back(utf8_len(line + line_pos));
        } else if (k == 18) {                       // Ctrl+R
            int r = reverse_search();
            if (r < 0) return false;
            if (r > 0) { write("\n", 1); return true; }
            hpos = hist_count;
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

// Bellekteki geçmişe ekler (dosyaya yazmaz)
static void push_history(const char *s, size_t n) {
    if (hist_count > 0 && strlen(history[hist_count - 1]) == n && !memcmp(history[hist_count - 1], s, n)) return;
    if (hist_count == HIST_MAX) {
        free(history[0]);
        for (int i = 1; i < HIST_MAX; i++) history[i - 1] = history[i];
        hist_count--;
    }
    char *copy = malloc(n + 1);
    if (!copy) return;
    memcpy(copy, s, n);
    copy[n] = 0;
    history[hist_count++] = copy;
}

// Kalıcı geçmiş: her komut dosyanın sonuna eklenir; dosya HIST_MAX'ın iki katını geçince
// bellektekiyle (son HIST_MAX) yeniden yazılır. Boşlukla başlayan komutlar kaydedilmez.
static int file_lines;

static void rewrite_history(void) {
    size_t total = 0;
    for (int i = 0; i < hist_count; i++) total += strlen(history[i]) + 1;
    char *b = malloc(total + 1);
    if (!b) return;
    size_t w = 0;
    for (int i = 0; i < hist_count; i++) {
        size_t n = strlen(history[i]);
        memcpy(b + w, history[i], n);
        w += n;
        b[w++] = '\n';
    }
    file_write(HIST_FILE, b, w, false);
    free(b);
    file_lines = hist_count;
}

void load_history(void) {
    struct anka_stat st;
    if (stat(HIST_FILE, &st) < 0 || st.size == 0 || st.size > 1 << 20) return;
    char *b = malloc(st.size + 1);
    if (!b) return;
    long n = file_read(HIST_FILE, b, st.size);
    if (n > 0) {
        b[n] = 0;
        for (char *l = b; *l; ) {
            char *e = strchr(l, '\n');
            size_t len = e ? (size_t)(e - l) : strlen(l);
            if (len && len <= LINE_MAX) { push_history(l, len); file_lines++; }
            l += len + (e ? 1 : 0);
        }
    }
    free(b);
}

void clear_history(void) {
    for (int i = 0; i < hist_count; i++) free(history[i]);
    hist_count = 0;
    unlink(HIST_FILE, false);
    file_lines = 0;
}

void add_history(void) { add_history_text(line, line_len); }

void add_history_text(const char *s, size_t n) {
    if (n == 0 || n > LINE_MAX || s[0] == ' ') return;
    int before = hist_count;
    char *last = hist_count ? history[hist_count - 1] : NULL;
    push_history(s, n);
    if (hist_count == before && hist_count && history[hist_count - 1] == last) return;   // aynısı: eklenmedi
    if (!interactive) return;
    if (++file_lines > 2 * HIST_MAX) { rewrite_history(); return; }
    char buf[LINE_MAX + 2];
    memcpy(buf, s, n);
    buf[n] = '\n';
    file_write(HIST_FILE, buf, n + 1, true);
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
                 : !quote && (c == ' ' || c == '\'' || c == '"' || c == '\\' || c == '|' || c == '<' || c == '>' || c == '&');
        if (esc && !insert_text("\\", 1)) return;
        if (!insert_text(&c, 1)) return;
    }
}

static void add_commands(const char *prefix, size_t plen) {
    for (size_t i = 0; i < num_builtins; i++) {
        const char *b = builtins[i][0];
        if (b[0] >= 'a' && b[0] <= 'z' && !strchr(b, ' ')) add_match(b, false, prefix, plen);
    }
    static struct anka_dirent e[96];
    for (int d = 0; d < NUM_PROG_DIRS; d++) {
        long n = readdir(prog_dirs[d], e, 96);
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
            if (*s == '<') { redir_next = true; s++; continue; }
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

