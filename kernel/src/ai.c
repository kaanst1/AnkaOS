// Mark AI istemcisi. İki yol:
//   1) Ağ (öncelikli): Mark'ın /chat/stream API'sine HTTP POST, cevap SSE akışı olarak okunur.
//      Adres varsayılan 10.0.2.2:8000 (QEMU user ağında Mac'in kendisi); /ev/mark.conf ile değişir:
//        adres=10.0.2.2:8000
//        anahtar=...          (Mark require_auth açıksa; bu dosya sadece kullanıcının diskinde durur)
//   2) Seri köprü (yedek): COM2 + Mac'te tools/anka_bridge.py
#include <stddef.h>
#include <stdint.h>
#include "ai.h"
#include "serial.h"
#include "console.h"
#include "kprintf.h"
#include "keyboard.h"
#include "timer.h"
#include "irq.h"
#include "gfx.h"
#include "ui.h"
#include "net.h"
#include "vfs.h"
#include "mm.h"
#include "sched.h"

#define ACK 0x06
#define EOT 0x04
#define NAK 0x15

#define COLOR_MARK 0x4CC9F0
#define COLOR_TEXT 0xE0DED4
#define COLOR_DIM  0x8D8B85
#define COLOR_ERR  0xEF476F

#define ACK_TIMEOUT_MS    1500
#define ANSWER_TIMEOUT_MS 180000   // bu kadar süre hiç bayt gelmezse vazgeç

static bool port_ok;

// ---- Mark adresi (/ev/mark.conf) ----------------------------------------------------

static char mark_host[64] = "10.0.2.2";
static uint16_t mark_port = 8000;
static char mark_key[128];
static char addr_buf[80];

static const char *mark_addr_str(void) {
    ksnprintf(addr_buf, sizeof addr_buf, "%s:%u", mark_host, mark_port);
    return addr_buf;
}

static void load_config(void) {
    // Her seferinde varsayılandan başla: dosya silinirse/değişirse eski değer kalmasın
    const char *def = "10.0.2.2";
    for (int i = 0; ; i++) { mark_host[i] = def[i]; if (!def[i]) break; }
    mark_port = 8000;
    mark_key[0] = '\0';
    struct vnode *f;
    if (vfs_resolve(NULL, "/ev/mark.conf", &f) != VFS_OK || f->type != VFS_FILE) return;
    char buf[512];
    int64_t n = vfs_read(f, 0, buf, sizeof buf - 1);
    if (n <= 0) return;
    buf[n] = '\0';
    for (char *line = buf; *line; ) {
        char *end = line;
        while (*end && *end != '\n') end++;
        char saved = *end;
        *end = '\0';
        if (line[0] == 'a' && line[1] == 'd' && line[2] == 'r' && line[3] == 'e' && line[4] == 's' && line[5] == '=') {
            char *v = line + 6;
            size_t i = 0;
            while (*v && *v != ':' && i < sizeof mark_host - 1) mark_host[i++] = *v++;
            mark_host[i] = '\0';
            if (*v == ':') {
                uint32_t p = 0;
                for (v++; *v >= '0' && *v <= '9'; v++) p = p * 10 + (uint32_t)(*v - '0');
                if (p > 0 && p < 65536) mark_port = (uint16_t)p;
            }
        } else if (line[0] == 'a' && line[1] == 'n' && line[2] == 'a' && line[3] == 'h' && line[4] == 't' &&
                   line[5] == 'a' && line[6] == 'r' && line[7] == '=') {
            size_t i = 0;
            for (char *v = line + 8; *v && *v != '\r' && i < sizeof mark_key - 1; v++) mark_key[i++] = *v;
            mark_key[i] = '\0';
        }
        *end = saved;
        line = *end ? end + 1 : end;
    }
}

void ai_init(void) {
    serial2_init();
    port_ok = serial2_present();
}

static void drain(void) {
    while (serial2_read() >= 0) { }
}

// Belirli bir baytı bekler; zaman aşımında false.
static bool wait_byte(int want, uint64_t timeout_ms) {
    uint64_t deadline = timer_ticks() + timeout_ms * TIMER_HZ / 1000;
    while (timer_ticks() < deadline) {
        int c = serial2_read();
        if (c == want) return true;
        if (c < 0) cpu_idle();
    }
    return false;
}

static bool bridge_available(void) {
    if (!port_ok) return false;
    drain();
    serial2_write("P\n", 2);
    return wait_byte(ACK, 300) && wait_byte(EOT, 300);
}

static void bridge_missing(void) {
    console_set_color(COLOR_ERR);
    kprintf("Mark'a bağlanılamadı: ne ağdan (%s) ne de seri köprüden ulaşılabildi.\n", mark_addr_str());
    console_set_color(COLOR_DIM);
    kprintf("Mark (anka-api) Mac'te çalışıyor mu? Adres için /ev/mark.conf; seri köprü için 'make run-ai'.\n");
    console_set_color(COLOR_TEXT);
}

static void bridge_reset(void) {
    if (!bridge_available()) { bridge_missing(); return; }
    serial2_write("R\n", 2);
    if (wait_byte(ACK, ACK_TIMEOUT_MS) && wait_byte(EOT, ACK_TIMEOUT_MS)) {
        console_set_color(COLOR_DIM);
        kprintf("Mark ile yeni sohbet başladı.\n");
        console_set_color(COLOR_TEXT);
    }
}

static void bridge_ask(const char *question) {
    if (!port_ok) { bridge_missing(); return; }
    drain();

    size_t len = 0;
    while (question[len]) len++;
    serial2_write("Q", 1);
    serial2_write(question, len);
    serial2_write("\n", 1);

    if (!wait_byte(ACK, ACK_TIMEOUT_MS)) { bridge_missing(); return; }

    console_set_word_wrap(true);
    const char *thinking = "Mark düşünüyor...";
    console_set_color(COLOR_DIM);
    console_write(thinking);
    bool thinking_shown = true;

    char utf8[5];
    int utf8_len = 0, utf8_need = 0;
    bool cancelled = false, error = false;
    uint64_t last_byte = timer_ticks();

    for (;;) {
        // Ctrl+C: köprüye iptal gönder, gelen kalan baytları EOT'ye kadar yut
        while (keyboard_has_key()) {
            if (keyboard_getkey() == 3 && !cancelled) {
                cancelled = true;
                serial2_write("C\n", 2);
            }
        }

        int c = serial2_read();
        if (c < 0) {
            if (timer_ticks() - last_byte > (uint64_t)ANSWER_TIMEOUT_MS * TIMER_HZ / 1000) {
                cancelled = true;
                break;
            }
            cpu_idle();
            continue;
        }
        last_byte = timer_ticks();

        if (thinking_shown && !cancelled) {
            // "düşünüyor..." yazısını sil, yerine "Mark: " koy
            for (const char *p = thinking; *p; ) { utf8_next(&p); console_putc('\b'); }
            console_set_color(COLOR_MARK);
            kprintf("Mark: ");
            console_set_color(COLOR_TEXT);
            thinking_shown = false;
        }

        if (c == EOT) break;
        if (c == NAK) {
            error = true;
            console_set_color(COLOR_ERR);
            kprintf("[hata] ");
            continue;
        }
        if (cancelled) continue;

        // UTF-8 baytlarını tam karakter olunca bas
        uint8_t b = (uint8_t)c;
        if (utf8_need == 0) {
            utf8_len = 0;
            utf8_need = b < 0x80 ? 1 : (b & 0xE0) == 0xC0 ? 2 : (b & 0xF0) == 0xE0 ? 3 : 4;
        }
        utf8[utf8_len++] = (char)b;
        if (utf8_len == utf8_need) {
            utf8[utf8_len] = '\0';
            kprintf("%s", utf8);
            utf8_need = 0;
        }
    }

    if (cancelled) {
        console_set_color(COLOR_DIM);
        kprintf(thinking_shown ? " iptal edildi." : " [iptal]");
    }
    (void)error;
    console_set_color(COLOR_TEXT);
    kprintf("\n");
    console_set_word_wrap(false);
}


// ---- Ağ üzerinden Mark (HTTP + SSE) -------------------------------------------------

#define HISTORY_TURNS 6
static char *hist_role[HISTORY_TURNS * 2], *hist_text[HISTORY_TURNS * 2];
static int hist_n;

static char *kstrdup(const char *s, size_t n) {
    char *d = kmalloc(n + 1);
    if (!d) return NULL;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
    d[n] = '\0';
    return d;
}

static void history_add(const char *role, const char *text, size_t len) {
    if (hist_n == HISTORY_TURNS * 2) {            // en eski turu at
        kfree(hist_text[0]); kfree(hist_text[1]);
        for (int i = 2; i < hist_n; i++) { hist_role[i - 2] = hist_role[i]; hist_text[i - 2] = hist_text[i]; }
        hist_n -= 2;
    }
    char *t = kstrdup(text, len);
    if (!t) return;
    hist_role[hist_n] = (char *)role;
    hist_text[hist_n++] = t;
}

static void history_clear(void) {
    for (int i = 0; i < hist_n; i++) kfree(hist_text[i]);
    hist_n = 0;
}

// JSON metin değeri olarak kaçışlayıp ekler
static size_t json_str(char *out, size_t pos, size_t cap, const char *s) {
    if (pos < cap) out[pos++] = '"';
    for (; *s && pos + 7 < cap; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { out[pos++] = '\\'; out[pos++] = (char)c; }
        else if (c == '\n') { out[pos++] = '\\'; out[pos++] = 'n'; }
        else if (c == '\r') { out[pos++] = '\\'; out[pos++] = 'r'; }
        else if (c == '\t') { out[pos++] = '\\'; out[pos++] = 't'; }
        else if (c < 0x20) pos += (size_t)ksnprintf(out + pos, cap - pos, "\\u%04x", c);
        else out[pos++] = (char)c;
    }
    if (pos < cap) out[pos++] = '"';
    return pos;
}

// Fontta olmayan karakterleri yakın karşılıklarına çevirir, "**" kalınlık işaretlerini atar
static bool pending_star;

static void emit_codepoint(uint32_t cp) {
    const char *rep = NULL;
    char one[5] = { 0 };
    switch (cp) {
    case 0x2018: case 0x2019: rep = "'"; break;
    case 0x201C: case 0x201D: rep = "\""; break;
    case 0x2013: case 0x2014: rep = "-"; break;
    case 0x2026: rep = "..."; break;
    case 0x2022: rep = "*"; break;
    case 0x2192: rep = "->"; break;
    case 0x00A0: rep = " "; break;
    case 0x00E2: rep = "a"; break;
    case 0x00EE: rep = "i"; break;
    case 0x00FB: rep = "u"; break;
    case 0x00E9: rep = "e"; break;
    case '\r': return;
    }
    if (!rep) {
        if (cp > 0xFFFF || (cp >= 0x2600 && cp <= 0x27BF) || (cp >= 0xFE00 && cp <= 0xFE0F) || cp == 0x200D) return; // emoji
        int n = 0;
        if (cp < 0x80) one[n++] = (char)cp;
        else if (cp < 0x800) { one[n++] = (char)(0xC0 | (cp >> 6)); one[n++] = (char)(0x80 | (cp & 0x3F)); }
        else { one[n++] = (char)(0xE0 | (cp >> 12)); one[n++] = (char)(0x80 | ((cp >> 6) & 0x3F)); one[n++] = (char)(0x80 | (cp & 0x3F)); }
        rep = one;
    }
    kputs(rep);
}

static void emit_text(const char *s) {
    while (*s) {
        uint32_t cp = utf8_next(&s);
        if (cp == '*') {
            if (pending_star) { pending_star = false; continue; }   // "**" -> hiç
            pending_star = true;
            continue;
        }
        if (pending_star) { pending_star = false; emit_codepoint('*'); }
        emit_codepoint(cp);
    }
}

// HTTP cevap gövdesini (gerekirse chunked kodlamayı çözerek) SSE satırlarına ayırır
struct sse_state {
    bool chunked;
    int64_t chunk_left;         // -1: boyut satırı bekleniyor
    char size_line[20];
    int size_len;
    bool chunk_crlf;            // parça sonundaki \r\n atlanıyor
    char line[2048];
    size_t line_len;
    char event[8192];
    size_t event_len;
    bool got_token, error, done;   // done: sunucu "[DONE]" gönderdi
    char *answer;
    size_t answer_len, answer_cap;
};

static void sse_event(struct sse_state *st) {
    st->event[st->event_len] = '\0';
    const char *t = st->event;
    // Mark cevabın bittiğini bildirdi (2026-12-29'dan beri): yazdırma, okumayı bitir.
    if (t[0] == '[' && t[1] == 'D' && t[2] == 'O' && t[3] == 'N' && t[4] == 'E' && t[5] == ']' && !t[6]) {
        st->done = true;
        st->event_len = 0;
        return;
    }
    if (!st->got_token) {      // "düşünüyor..." yazısını kaldır, "Mark: " yaz
        st->got_token = true;
        for (const char *p = "Mark düşünüyor..."; *p; ) { utf8_next(&p); console_putc('\b'); }
        console_set_color(COLOR_MARK);
        kprintf("Mark: ");
        console_set_color(COLOR_TEXT);
    }
    if (t[0] == '[' && t[1] == 'e' && t[2] == 'r' && t[3] == 'r') {   // "[error] ..."
        st->error = true;
        console_set_color(COLOR_ERR);
        kprintf("[hata]");
        emit_text(t + 7);
        console_set_color(COLOR_TEXT);
    } else if (t[0] == '[' && t[1] == 'C' && t[2] == 'O') {          // "[CONFIRM] ..."
        kprintf("(Bu işlem onay istiyor; AnkaOS'tan henüz onaylanamıyor.)");
    } else {
        emit_text(t);
        // Cevabı geçmiş için biriktir
        size_t l = st->event_len;
        if (st->answer_len + l + 1 > st->answer_cap) {
            size_t nc = (st->answer_cap ? st->answer_cap * 2 : 1024);
            while (nc < st->answer_len + l + 1) nc *= 2;
            char *na = krealloc(st->answer, nc);
            if (na) { st->answer = na; st->answer_cap = nc; }
        }
        if (st->answer_len + l + 1 <= st->answer_cap) {
            for (size_t i = 0; i < l; i++) st->answer[st->answer_len + i] = t[i];
            st->answer_len += l;
        }
    }
    st->event_len = 0;
}

static void sse_line(struct sse_state *st) {
    st->line[st->line_len] = '\0';
    if (st->line_len && st->line[st->line_len - 1] == '\r') st->line[--st->line_len] = '\0';
    if (st->line_len == 0) {                          // boş satır: olay sonu
        if (st->event_len) sse_event(st);
    } else if (st->line_len >= 5 && st->line[0] == 'd' && st->line[1] == 'a' && st->line[2] == 't' &&
               st->line[3] == 'a' && st->line[4] == ':') {
        const char *v = st->line + 5;
        if (*v == ' ') v++;
        if (st->event_len) st->event[st->event_len++] = '\n';   // çok satırlı data
        for (; *v && st->event_len < sizeof st->event - 1; v++) st->event[st->event_len++] = *v;
    }
    st->line_len = 0;
}

static void body_byte(struct sse_state *st, char c) {
    if (c == '\n') sse_line(st);
    else if (st->line_len < sizeof st->line - 1) st->line[st->line_len++] = c;
}

static void feed(struct sse_state *st, const char *data, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char c = data[i];
        if (!st->chunked) { body_byte(st, c); continue; }
        if (st->chunk_crlf) {                         // parça sonu \r\n
            if (c == '\n') { st->chunk_crlf = false; st->chunk_left = -1; }
            continue;
        }
        if (st->chunk_left < 0) {                     // onaltılık boyut satırı
            if (c == '\n') {
                int64_t v = 0;
                for (int k = 0; k < st->size_len; k++) {
                    char h = st->size_line[k];
                    if (h >= '0' && h <= '9') v = v * 16 + (h - '0');
                    else if (h >= 'a' && h <= 'f') v = v * 16 + (h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') v = v * 16 + (h - 'A' + 10);
                    else break;
                }
                st->size_len = 0;
                st->chunk_left = v;
                if (v == 0) st->chunk_left = -2;      // son parça
            } else if (st->size_len < (int)sizeof st->size_line - 1) {
                st->size_line[st->size_len++] = c;
            }
            continue;
        }
        if (st->chunk_left == -2) continue;
        body_byte(st, c);
        if (--st->chunk_left == 0) st->chunk_crlf = true;
    }
}

// true: Mark'a ağdan ulaşıldı (cevap ya da hata gösterildi); false: bağlanılamadı (yedek yol denensin)
static bool http_ask(const char *question) {
    if (!net_cfg.configured) return false;
    load_config();
    ip4_t ip;
    if (!net_lookup(mark_host, &ip)) return false;
    struct tcp_conn *c = tcp_connect(ip, mark_port, 1500);
    if (!c) return false;

    // İstek gövdesi: {"message": "...", "history": [{"role": "...", "content": "..."}, ...]}
    size_t cap = 4096;
    for (int i = 0; i < hist_n; i++) { size_t l = 0; while (hist_text[i][l]) l++; cap += l * 2 + 64; }
    for (size_t l = 0; question[l]; l++) cap += 2;
    char *body = kmalloc(cap);
    char *req = body ? kmalloc(cap + 512) : NULL;
    struct sse_state *st = req ? kzalloc(sizeof *st) : NULL;
    if (!st) { kfree(body); kfree(req); tcp_close(c); return false; }
    size_t n = (size_t)ksnprintf(body, cap, "{\"message\": ");
    n = json_str(body, n, cap, question);
    n += (size_t)ksnprintf(body + n, cap - n, ", \"history\": [");
    for (int i = 0; i < hist_n; i++) {
        n += (size_t)ksnprintf(body + n, cap - n, "%s{\"role\": \"%s\", \"content\": ", i ? ", " : "", hist_role[i]);
        n = json_str(body, n, cap, hist_text[i]);
        n += (size_t)ksnprintf(body + n, cap - n, "}");
    }
    n += (size_t)ksnprintf(body + n, cap - n, "]}");

    // HTTP/1.0: sunucu chunked kullanmak zorunda kalmaz, gövdenin sonu bağlantının kapanmasıdır
    size_t rl = (size_t)ksnprintf(req, cap + 512,
        "POST /chat/stream HTTP/1.0\r\nHost: %s:%u\r\nUser-Agent: AnkaOS/%s\r\nContent-Type: application/json\r\n"
        "Accept: text/event-stream\r\nContent-Length: %lu\r\n%s%s%s\r\n",
        mark_host, mark_port, ANKAOS_VERSION, (uint64_t)n,
        mark_key[0] ? "x-api-key: " : "", mark_key, mark_key[0] ? "\r\n" : "");
    for (size_t i = 0; i < n; i++) req[rl + i] = body[i];
    bool sent = tcp_send(c, req, rl + n);
    kfree(req);
    kfree(body);
    if (!sent) { kfree(st); tcp_close(c); return false; }

    console_set_word_wrap(true);
    console_set_color(COLOR_DIM);
    console_write("Mark düşünüyor...");
    pending_star = false;
    st->chunk_left = -1;

    // Başlıkları oku, sonra gövdeyi akış halinde işle
    char buf[1024];
    char head[2048];
    size_t head_len = 0;
    bool in_body = false, cancelled = false, failed = false;
    int status = 0;
    uint64_t start = timer_ticks(), last_data = start;
    keyboard_take_ctrl_c();
    for (;;) {
        if (keyboard_take_ctrl_c() || task_current()->kill_requested) { cancelled = true; break; }
        int64_t r = tcp_recv(c, buf, sizeof buf, 200);
        uint64_t now = timer_ticks();
        if (r == -2) {
            // Mark bazen akış bitince bağlantıyı açık tutuyor: ilk tokendan sonra 8 sn sessizlik = bitti
            if (st->got_token && now - last_data > 8 * TIMER_HZ) break;
            if (now - start > 170 * TIMER_HZ) { failed = true; break; }
            continue;
        }
        if (r <= 0) break;                          // kapandı ya da sıfırlandı
        last_data = now;
        size_t off = 0;
        if (!in_body) {
            for (; off < (size_t)r && !in_body; off++) {
                if (head_len < sizeof head - 1) head[head_len++] = buf[off];
                if (head_len >= 4 && head[head_len - 4] == '\r' && head[head_len - 3] == '\n' &&
                    head[head_len - 2] == '\r' && head[head_len - 1] == '\n') in_body = true;
            }
            if (!in_body) continue;
            head[head_len] = '\0';
            // "HTTP/1.x NNN"
            for (size_t i = 9; i < 12 && i < head_len; i++) status = status * 10 + (head[i] - '0');
            // Transfer-Encoding: chunked var mı (küçük/büyük harf duyarsız)
            for (size_t i = 0; i + 7 <= head_len; i++) {
                const char *w = "chunked";
                size_t k = 0;
                while (k < 7 && (head[i + k] | 0x20) == w[k]) k++;
                if (k == 7) st->chunked = true;
            }
            if (status != 200) { failed = true; break; }
        }
        feed(st, buf + off, (size_t)r - off);
        if (st->done) break;                        // [DONE]: kapanmayı bekleme
    }
    tcp_close(c);
    if (st->line_len) sse_line(st);
    if (st->event_len) sse_event(st);

    if (!st->got_token) {   // hiç cevap gelmedi: "düşünüyor..." yazısını sil
        for (const char *p = "Mark düşünüyor..."; *p; ) { utf8_next(&p); console_putc('\b'); }
    }
    if (cancelled) {
        keyboard_flush();   // Ctrl+C tuşunun kendisi kabuğun satırına düşmesin
        console_set_color(COLOR_DIM);
        kprintf(st->got_token ? " [iptal]" : "iptal edildi.");
    }
    else if (failed) {
        console_set_color(COLOR_ERR);
        if (status && status != 200) kprintf("Mark HTTP %d döndürdü%s", status, status == 401 ? " (API anahtarı gerekli: /ev/mark.conf)" : "");
        else kprintf("Mark zamanında cevap vermedi");
    }
    if (pending_star) emit_codepoint('*');
    console_set_color(COLOR_TEXT);
    kprintf("\n");
    console_set_word_wrap(false);

    if (st->got_token && !st->error && !cancelled && st->answer) {
        size_t ql = 0;
        while (question[ql]) ql++;
        history_add("user", question, ql);
        history_add("assistant", st->answer, st->answer_len);
    }
    kfree(st->answer);
    kfree(st);
    return true;
}

static bool http_reachable(void) {
    if (!net_cfg.configured) return false;
    load_config();
    ip4_t ip;
    if (!net_lookup(mark_host, &ip)) return false;
    struct tcp_conn *c = tcp_connect(ip, mark_port, 1000);
    if (!c) return false;
    tcp_close(c);
    return true;
}

// ---- genel API: önce ağ, sonra seri köprü ---------------------------------------

bool ai_available(void) { return http_reachable() || bridge_available(); }

const char *ai_describe(void) {
    static char d[96];
    if (http_reachable()) ksnprintf(d, sizeof d, "ağ üzerinden (%s)", mark_addr_str());
    else if (bridge_available()) ksnprintf(d, sizeof d, "seri köprü üzerinden (COM2)");
    else return NULL;
    return d;
}

void ai_ask(const char *question) {
    if (http_ask(question)) return;
    bridge_ask(question);
}

void ai_reset(void) {
    history_clear();
    if (http_reachable()) {
        console_set_color(COLOR_DIM);
        kprintf("Mark ile yeni sohbet başladı.\n");
        console_set_color(COLOR_TEXT);
        return;
    }
    bridge_reset();
}
