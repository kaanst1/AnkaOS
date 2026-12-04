#pragma once
#include <stdint.h>
#include <stdbool.h>

// Çok çekirdek (ilk aşama): yardımcı işlemciler (AP) uyandırılır ve kendi aralarında paylaşılan
// hiçbir kernel yapısına dokunmayan hesaplama işlerini paralel çalıştırır. Zamanlayıcı, programlar ve
// sürücüler şimdilik sadece ilk işlemcide (BSP) çalışır.
#define SMP_MAX_CPUS 16

struct limine_mp_response;
void smp_init(struct limine_mp_response *mp);
int smp_cpu_count(void);        // çalışan işlemci sayısı (BSP dahil)
uint32_t smp_lapic_id(int cpu);

// fn(cpu, ncpu, arg) tüm çalışan işlemcilerde aynı anda çalışır; hepsi bitince döner.
// fn sadece kendi stack'ini ve arg'ı kullanmalı (kilit, heap, ekran yok).
typedef void (*smp_job_fn)(int cpu, int ncpu, void *arg);
void smp_run(smp_job_fn fn, void *arg);
