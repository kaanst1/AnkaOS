// Çok çekirdek: Limine'nin park ettiği yardımcı işlemcileri (AP) uyandırır ve iş dağıtır.
//
// Her AP: GDT ve IDT'yi yükler, Local APIC'i açar, sonra bir iş döngüsünde bekler. Boştayken
// "sti; hlt" ile uyur (Mac'in işlemcisini boşuna yakmaz); yeni iş gelince IPI ile uyandırılır.
// STI kesmeleri bir talimat gecikmeyle açtığı için, iş kontrolü ile uyku arasında gelen IPI kaybolmaz.
#include <limine.h>
#include "smp.h"
#include "gdt.h"
#include "idt.h"
#include "irq.h"
#include "sched.h"
#include "timer.h"

static int cpu_total = 1;
static volatile int online = 1;                  // BSP zaten çalışıyor
static uint32_t lapic_ids[SMP_MAX_CPUS];

static struct {
    smp_job_fn fn;
    void *arg;
    int ncpu;
    volatile uint64_t gen;                       // her yeni işte artar
    volatile int done;                           // biten AP sayısı
} job;

static struct rmutex job_mutex;

static void ap_main(struct limine_mp_info *info) {
    int idx = (int)info->extra_argument;
    gdt_load();
    idt_load();
    lapic_init_ap();
    __atomic_add_fetch(&online, 1, __ATOMIC_SEQ_CST);

    uint64_t seen = 0;
    for (;;) {
        __asm__ volatile ("cli");
        uint64_t g = __atomic_load_n(&job.gen, __ATOMIC_ACQUIRE);
        if (g != seen) {
            seen = g;
            if (idx < job.ncpu) job.fn(idx, job.ncpu, job.arg);
            __atomic_add_fetch(&job.done, 1, __ATOMIC_RELEASE);
            continue;
        }
        __asm__ volatile ("sti; hlt");           // IPI gelene kadar uyu
    }
}

void smp_init(struct limine_mp_response *mp) {
    if (!mp || !lapic_ready()) return;
    int n = 0;
    for (uint64_t i = 0; i < mp->cpu_count && n < SMP_MAX_CPUS; i++) {
        struct limine_mp_info *c = mp->cpus[i];
        if (c->lapic_id == mp->bsp_lapic_id) { lapic_ids[0] = c->lapic_id; continue; }
        n++;
        lapic_ids[n] = c->lapic_id;
        c->extra_argument = (uint64_t)n;
        // Limine: önce extra_argument, sonra goto_address'e (en az release sıralı) atomik yazım
        __atomic_store_n(&c->goto_address, ap_main, __ATOMIC_SEQ_CST);
    }
    cpu_total = n + 1;
    // AP'lerin hazır olmasını kısa süre bekle
    for (uint64_t end = timer_ticks() + TIMER_HZ; timer_ticks() < end && online < cpu_total; ) task_sleep_ms(1);
}

int smp_cpu_count(void) { return online; }
uint32_t smp_lapic_id(int cpu) { return cpu >= 0 && cpu < cpu_total ? lapic_ids[cpu] : 0; }

void smp_run(smp_job_fn fn, void *arg) {
    rmutex_lock(&job_mutex);
    int n = online;
    job.fn = fn;
    job.arg = arg;
    job.ncpu = n;
    __atomic_store_n(&job.done, 0, __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&job.gen, 1, __ATOMIC_RELEASE);
    for (int i = 1; i < n; i++) lapic_send_ipi(lapic_ids[i], IPI_VECTOR);
    fn(0, n, arg);                               // BSP kendi payını yapar
    while (__atomic_load_n(&job.done, __ATOMIC_ACQUIRE) < n - 1) __asm__ volatile ("pause");
    rmutex_unlock(&job_mutex);
}
