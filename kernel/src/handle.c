// Kullanıcı programlarının handle tabloları, pipe'lar ve TCP bağlantı sahipliği.
#include "handle.h"
#include "mm.h"
#include "irq.h"
#include "net.h"
#include "uwin.h"

struct pipe {
    uint8_t buf[PIPE_SIZE];
    size_t head, len;
    int readers, writers;       // açık uç sayıları (her handle bir referans)
};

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
    while (done < len) {
        if (p->readers <= 0) return done ? (int64_t)done : EPIPE;
        if (task_current()->kill_requested) return done ? (int64_t)done : EPIPE;
        uint64_t f = irq_save();
        size_t room = PIPE_SIZE - p->len, n = len - done < room ? len - done : room;
        for (size_t i = 0; i < n; i++) p->buf[(p->head + p->len + i) % PIPE_SIZE] = d[done + i];
        p->len += n;
        irq_restore(f);
        done += n;
        if (done < len) task_sleep_ms(1);    // tampon dolu: okuyanı bekle
    }
    return (int64_t)len;
}

int64_t pipe_read(struct pipe *p, void *buf, size_t max, bool nonblock) {
    while (p->len == 0) {
        if (p->writers <= 0) return 0;        // EOF
        if (nonblock) return -11;
        if (task_current()->kill_requested) return 0;
        task_sleep_ms(1);
    }
    uint64_t f = irq_save();
    size_t n = p->len < max ? p->len : max;
    for (size_t i = 0; i < n; i++) ((uint8_t *)buf)[i] = p->buf[(p->head + i) % PIPE_SIZE];
    p->head = (p->head + n) % PIPE_SIZE;
    p->len -= n;
    irq_restore(f);
    return (int64_t)n;
}
