#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "sched.h"

// Kullanıcı programları (ring 3) için sanal adres düzeni
#define USER_STACK_TOP   0x00007FFFFFFFF000ULL
#define USER_STACK_PAGES 16                      // 64 KiB
#define USER_MAX_ARGS    16

// path'teki ELF programını yeni bir adres alanında başlatır. Program bitince *exit_code
// yazılır ve *done true olur. Hata olursa NULL döner ve *err'e açıklama yazılır.
struct task *process_spawn(const char *path, int argc, char **argv, void *cwd,
                           int *exit_code, volatile bool *done, const char **err);

// Çalışan programı sonlandırır (sistem çağrısından ya da hata işleyicisinden). Geri dönmez.
void process_exit(int code) __attribute__((noreturn));
