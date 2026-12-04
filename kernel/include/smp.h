#pragma once
#include <stdint.h>
#include <stdbool.h>

// Çok çekirdek: yardımcı işlemciler (AP) zamanlayıcıya katılır; kullanıcı programları tüm işlemcilerde
// paralel çalışır, kernel kodu çekirdek kilidi (BKL) altında tek seferde tek işlemcide.
#define SMP_MAX_CPUS 16

struct limine_mp_response;
void smp_init(struct limine_mp_response *mp);
int smp_cpu_count(void);        // çalışan işlemci sayısı (BSP dahil)
uint32_t smp_lapic_id(int cpu);

// fn(cpu, ncpu, arg) tüm çalışan işlemcilerde aynı anda çalışır; hepsi bitince döner.
// fn sadece kendi stack'ini ve arg'ı kullanmalı (kilit, heap, ekran yok).
typedef void (*smp_job_fn)(int cpu, int ncpu, void *arg);
void smp_run(smp_job_fn fn, void *arg);
void smp_broadcast_tick(void);   // PIT kesmesinden: diğer işlemcilere zaman dilimi tick'i
