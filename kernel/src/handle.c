// Kullanıcı programlarının handle tabloları, pipe'lar ve TCP bağlantı sahipliği.
#include "handle.h"
#include "mm.h"
#include "irq.h"
#include "net.h"
#include "uwin.h"
#include "memops.h"

struct pipe {
    uint8_t buf[PIPE_SIZE];
    size_t head, len;
    int readers, writers;       // açık uç sayıları (her handle bir referans)
    struct task *rwait, *wwait; // veri / yer bekleyen görev: olay olunca hemen uyandırılır
};

// Bekleyen görevi uyandırır (bekleme kaydını görev kendisi siler; birden çok bekleyen olursa
// diğerleri kısa zaman aşımıyla yine ilerler)
static void pipe_kick(struct task *t) { if (t) task_wake(t); }
#define PIPE_WAIT_MS 20         // kaçan uyandırmaya karşı üst sınır

static bool ensure_table(struct task *t) {
    if (t->handles) return true;
    t->handles = kzalloc(sizeof(struct handle) * MAX_HANDLES);
    return t->handles != NULL;
}

int handle_alloc(struct task *t, enum handle_type type, void *obj) {
    if (!ensure_table(t)) return -12;
    for (int i = 0; i < MAX_HANDLES; i++) {
        if (t->handles[i].type == H_NONE) {
            t->handles[i] = (struct handle){ type, obj };
            uint64_t f = irq_save();
            if (type == H_PIPE_R) ((struct pipe *)obj)->readers++;
            if (type == H_PIPE_W) ((struct pipe *)obj)->writers++;
            irq_restore(f);
            return i;
        }
    }
    return -24;   // çok fazla açık handle
}

struct handle *handle_get(struct task *t, int h, enum handle_type type) {
    if (!t->handles || h < 0 || h >= MAX_HANDLES) return NULL;
    struct handle *e = &t->handles[h];
    return e->type == type ? e : NULL;
}

static void pipe_release(struct pipe *p, enum handle_type type) {
    uint64_t f = irq_save();
    if (type == H_PIPE_R) p->readers--;
    else p->writers--;
    bool dead = p->readers <= 0 && p->writers <= 0;
    if (!dead) { pipe_kick(p->rwait); pipe_kick(p->wwait); }   // EOF / kırık boru hemen görülsün
    irq_restore(f);
    if (dead) kfree(p);
}

int handle_close(struct task *t, int h) {
    if (!t->handles || h < 0 || h >= MAX_HANDLES || t->handles[h].type == H_NONE) return EBADF;
    struct handle e = t->handles[h];
    t->handles[h].type = H_NONE;
    if (e.type == H_TCP) tcp_close(e.obj);
    else if (e.type == H_WINDOW) uwin_destroy(e.obj);
    else pipe_release(e.obj, e.type);
    if (t->stdin_h == h) t->stdin_h = -1;
    if (t->stdout_h == h) t->stdout_h = -1;
    if (t->stderr_h == h) t->stderr_h = -1;
    return 0;
}

void handle_close_all(struct task *t) {
    if (!t->handles) return;
    for (int i = 0; i < MAX_HANDLES; i++) handle_close(t, i);
    kfree(t->handles);
    t->handles = NULL;
}

int handle_dup_to(struct task *from, int h, struct task *to) {
    if (!from->handles || h < 0 || h >= MAX_HANDLES) return EBADF;
    struct handle *e = &from->handles[h];
    if (e->type != H_PIPE_R && e->type != H_PIPE_W) return EBADF;   // soketler devredilmez
    return handle_alloc(to, e->type, e->obj);
}

struct pipe *pipe_create(void) { return kzalloc(sizeof(struct pipe)); }

int64_t pipe_write(struct pipe *p, const void *data, size_t len) {
    const uint8_t *d = data;
    size_t done = 0;
    struct task *me = task_current();
    while (done < len) {
        if (p->readers <= 0) return done ? (int64_t)done : EPIPE;
        if (me->kill_requested) return done ? (int64_t)done : EPIPE;
        uint64_t f = irq_save();
        size_t room = PIPE_SIZE - p->len, n = len - done < room ? len - done : room;
        size_t tail = (p->head + p->len) % PIPE_SIZE, first = PIPE_SIZE - tail < n ? PIPE_SIZE - tail : n;
        memcpy(p->buf + tail, d + done, first);                 // halka: sona kadar + baştan
        memcpy(p->buf, d + done + first, n - first);
        p->len += n;
        if (n) pipe_kick(p->rwait);
        irq_restore(f);
        done += n;
        if (done < len) {                                       // tampon dolu: okuyan yer açınca uyandırır
            p->wwait = me;
            task_sleep_ms(PIPE_WAIT_MS);
            if (p->wwait == me) p->wwait = NULL;
        }
    }
    return (int64_t)len;
}

int64_t pipe_read(struct pipe *p, void *buf, size_t max, bool nonblock) {
    struct task *me = task_current();
    while (p->len == 0) {
        if (p->writers <= 0) return 0;        // EOF
        if (nonblock) return -11;
        if (me->kill_requested) return 0;
        p->rwait = me;                        // yazan veri koyunca uyandırır
        task_sleep_ms(PIPE_WAIT_MS);
        if (p->rwait == me) p->rwait = NULL;
    }
    uint64_t f = irq_save();
    size_t n = p->len < max ? p->len : max;
    size_t first = PIPE_SIZE - p->head < n ? PIPE_SIZE - p->head : n;
    memcpy(buf, p->buf + p->head, first);
    memcpy((uint8_t *)buf + first, p->buf, n - first);
    p->head = (p->head + n) % PIPE_SIZE;
    p->len -= n;
    if (n) pipe_kick(p->wwait);
    irq_restore(f);
    return (int64_t)n;
}
