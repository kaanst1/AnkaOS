// Çok çekirdek: Limine'nin park ettiği yardımcı işlemcileri (AP) uyandırır ve zamanlayıcıya katar.
//
// Her AP: kendi GDT/TSS'ini ve IDT'yi yükler, Local APIC'i açar, sonra o anki akışı kendi
// "boşta" görevi yaparak zamanlayıcıya katılır. Zaman dilimleri için BSP her PIT tick'inde
// diğer işlemcilere bir IPI yollar. Kullanıcı programları her işlemcide çalışabilir; kernel kodu
// çekirdek kilidi (BKL) altında tek seferde tek işlemcide çalışır (bkz. sched.c).
#include <limine.h>
#include "smp.h"
#include "gdt.h"
#include "idt.h"
#include "irq.h"
#include "sched.h"
#include "timer.h"
#include "mm.h"

static int cpu_total = 1;
static volatile int online = 1;                  // BSP zaten çalışıyor
static volatile bool ticking;                    // tüm AP'ler hazır: tick IPI'ları başlasın
static uint32_t lapic_ids[SMP_MAX_CPUS];

static void ap_main(struct limine_mp_info *info) {
    int idx = (int)info->extra_argument;
    gdt_init_cpu(idx);
    idt_load();
    lapic_init_ap();
    bkl_lock();
    sched_init_ap(idx);
    __atomic_add_fetch(&online, 1, __ATOMIC_SEQ_CST);
    sched_idle_loop();                           // kilidi bırakır, tick/iş gelince zamanlayıcı devralır
}

void smp_init(struct limine_mp_response *mp) {
    if (!mp || !lapic_ready()) return;
    int n = 0;
    for (uint64_t i = 0; i < mp->cpu_count && n + 1 < SMP_MAX_CPUS; i++) {
        struct limine_mp_info *c = mp->cpus[i];
        if (c->lapic_id == mp->bsp_lapic_id) { lapic_ids[0] = c->lapic_id; continue; }
        n++;
        lapic_ids[n] = c->lapic_id;
        c->extra_argument = (uint64_t)n;
        // Limine: önce extra_argument, sonra goto_address'e (en az release sıralı) atomik yazım
        __atomic_store_n(&c->goto_address, ap_main, __ATOMIC_SEQ_CST);
    }
    cpu_total = n + 1;
    // AP'lerin hazır olmasını kısa süre bekle (uyurken çekirdek kilidi bırakılır, AP'ler alabilir)
    for (uint64_t end = timer_ticks() + TIMER_HZ; timer_ticks() < end && online < cpu_total; ) task_sleep_ms(1);
    ticking = online > 1;
}

void smp_broadcast_tick(void) {
    if (ticking && sched_aps_need_tick()) lapic_send_ipi_others(IPI_VECTOR);
}

int smp_cpu_count(void) { return online; }
uint32_t smp_lapic_id(int cpu) { return cpu >= 0 && cpu < cpu_total ? lapic_ids[cpu] : 0; }

// ---- paralel hesaplama işleri -------------------------------------------------
// Her AP için o işlemciye sabitlenmiş bir görev oluşturulur. İş fonksiyonu çekirdek kilidi
// bırakılarak çalışır (sadece kendi verisine dokunur), böylece tüm işlemciler gerçekten aynı anda hesaplar.

struct job {
    smp_job_fn fn;
    void *arg;
    int cpu, ncpu;
    volatile int *done;
};

static void job_task(void *a) {
    struct job *j = a;
    bkl_unlock();
    j->fn(j->cpu, j->ncpu, j->arg);
    bkl_lock();
    __atomic_add_fetch(j->done, 1, __ATOMIC_RELEASE);
    kfree(j);
}

static struct rmutex job_mutex;

void smp_run(smp_job_fn fn, void *arg) {
    rmutex_lock(&job_mutex);
    int n = online;
    volatile int done = 0;
    int started = 0;
    for (int i = 1; i < n; i++) {
        struct job *j = kmalloc(sizeof *j);
        if (!j) break;
        *j = (struct job){ fn, arg, i, n, &done };
        struct task *t = task_create_suspended("is", job_task, j, false);
        if (!t) { kfree(j); break; }
        t->pin = i + 1;
        task_resume(t);
        started++;
    }
    if (started != n - 1) {                       // bellek yok: hepsini burada yap
        for (int i = started + 1; i < n; i++) fn(i, n, arg);
    }
    bkl_unlock();                                 // kendi payını kilitsiz hesapla
    fn(0, n, arg);
    bkl_lock();
    while (__atomic_load_n(&done, __ATOMIC_ACQUIRE) < started) task_yield();
    rmutex_unlock(&job_mutex);
}
