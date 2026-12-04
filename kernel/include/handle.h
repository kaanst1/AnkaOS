#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "sched.h"

// Kullanıcı programlarının açık nesneleri: TCP bağlantıları ve pipe uçları.
// Her programın kendi tablosu var; numaralar (0-15) sadece o program için anlamlı.
#define MAX_HANDLES 16
#define PIPE_SIZE   16384

#define EPIPE  -32     // okuyan kalmadı
#define EBADF  -9      // geçersiz handle

enum handle_type { H_NONE, H_TCP, H_PIPE_R, H_PIPE_W, H_WINDOW };

struct pipe;
struct handle { enum handle_type type; void *obj; };

int handle_alloc(struct task *t, enum handle_type type, void *obj);   // numara ya da < 0
struct handle *handle_get(struct task *t, int h, enum handle_type type);
int handle_close(struct task *t, int h);
void handle_close_all(struct task *t);

// Pipe
struct pipe *pipe_create(void);
// Uçlara referans ekler (spawn ile çocuğa verirken)
int handle_dup_to(struct task *from, int h, struct task *to);
int64_t pipe_write(struct pipe *p, const void *data, size_t len);     // EPIPE: okuyan yok
int64_t pipe_read(struct pipe *p, void *buf, size_t max, bool nonblock); // 0: EOF, -11: veri yok
