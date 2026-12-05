#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "sched.h"

// Kullanıcı programları (ring 3) için sanal adres düzeni
#define USER_STACK_TOP   0x00007FFFFFFFF000ULL
#define USER_STACK_PAGES 16                      // 64 KiB
#define USER_MAX_ARGS    16
#define USER_ARG_MAX     1024     // bir argümanın en fazla uzunluğu (NUL dahil); toplamı yığının ilk sayfasına sığmalı

#define USER_HEAP_LIMIT  0x0000600000000000ULL   // sbrk en fazla buraya kadar büyür

// path'teki ELF programını yeni bir adres alanında başlatır. Program bitince status->code
// yazılır ve status->done true olur. Hata olursa NULL döner ve *err'e açıklama yazılır.
// io_from != NULL ise io_from'un in_h/out_h handle'ları çocuğun stdin/stdout'u olur (-1: ekran/klavye)
struct task *process_spawn(const char *path, int argc, char **argv, void *cwd,
                           struct proc_status *status, const char **err,
                           struct task *io_from, int in_h, int out_h);

// Çalışan programı sonlandırır (sistem çağrısından ya da hata işleyicisinden). Geri dönmez.
void process_exit(int code) __attribute__((noreturn));
