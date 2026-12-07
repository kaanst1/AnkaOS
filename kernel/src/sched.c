// Görev zamanlayıcı: kesintili (preemptive) round-robin, çok çekirdekli.
//
// Her görevin kendi stack'i var. Her işlemci tick'te sched_tick'i çağırır (BSP: PIT kesmesi,
// AP'ler: BSP'nin her tick'te yolladığı IPI); çalışan görev zaman dilimini (10 ms) doldurunca,
// ya da işlemci boştayken hazır görev varsa, schedule() sıradaki hazır göreve geçer.
//
// Tüm görevler tek bir dairesel listede. Kernel kodu "büyük çekirdek kilidi" (BKL) altında
// çalıştığı için listeye ve diğer kernel yapılarına aynı anda tek işlemci dokunur; tek
// işlemcili kernel'in "kesmeleri kapat = kimse araya giremez" varsayımı böylece korunur.
// Paralellik kullanıcı programlarından gelir: ring 3'te çalışan program kilidi tutmaz.
//
// Hangi görev nerede: kernel görevleri BSP'de (sürücüler, arayüz), kullanıcı programları her
// işlemcide, sabitlenmiş görevler (pin) sadece kendi işlemcisinde.
#include "sched.h"
#include "irq.h"
#include "timer.h"
#include "mm.h"
#include "kprintf.h"
#include "serial.h"
#include "gdt.h"
#include "idt.h"
#include "smp.h"
#include "format.h"

extern void context_switch(uint64_t *old_rsp, uint64_t new_rsp);
extern void task_trampoline(void);
void process_exit(int code) __attribute__((noreturn));

#define TASK_STACK_SIZE (32 * 1024)

struct cpu_sched {
    struct task *current, *idle;
    struct task *prev;              // az önce bırakılan görev (geçişten sonra running_on temizlenir)
    int slice_left;
    uint64_t ticks, busy, lock_misses, switches;
};
static struct cpu_sched cpus[SMP_MAX_CPUS];

static struct task boot_task;       // kmain'in akışı (shell), kendi stack'i Limine'den
static bool active;
static uint64_t next_id = 1;
static uint64_t switches;

static inline int cpu_id(void) { return gdt_cpu_index(); }
static inline struct cpu_sched *me(void) { return &cpus[cpu_id()]; }

// ---- büyük çekirdek kilidi (bilet kilidi: bekleyenler sırayla alır) ----------

static volatile uint32_t bkl_next, bkl_serving;
static volatile int bkl_owner = -1;

void bkl_lock(void) {
    uint32_t ticket = __atomic_fetch_add(&bkl_next, 1, __ATOMIC_ACQUIRE);
    while (__atomic_load_n(&bkl_serving, __ATOMIC_ACQUIRE) != ticket) __asm__ volatile ("pause");
    bkl_owner = cpu_id();
}

bool bkl_trylock(void) {
    uint32_t s = __atomic_load_n(&bkl_serving, __ATOMIC_ACQUIRE);
    uint32_t expected = s;
    if (!__atomic_compare_exchange_n(&bkl_next, &expected, s + 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return false;
    bkl_owner = cpu_id();
    return true;
}

void bkl_unlock(void) {
    bkl_owner = -1;
    __atomic_store_n(&bkl_serving, bkl_serving + 1, __ATOMIC_RELEASE);
}

bool bkl_mine(void) { return bkl_owner == cpu_id(); }
static bool bkl_contended(void) { return bkl_next - bkl_serving > 1; }

// -----------------------------------------------------------------------------

static void copy_name(char *dst, const char *src) {
    int i = 0;
    for (; src[i] && i < 23; i++) dst[i] = src[i];
    dst[i] = '\0';
}

bool sched_active(void) { return active; }
struct task *task_current(void) { return me()->current; }
uint64_t sched_switch_count(void) { return switches; }

// Boşta döngü: kilidi bırak, bir sonraki kesmeye kadar uyu. "sti; hlt" arası kesme kaçmaz.
void sched_idle_loop(void) {
    for (;;) {
        __asm__ volatile ("cli");
        if (bkl_mine()) bkl_unlock();
        __asm__ volatile ("sti; hlt");
    }
}
static void idle_fn(void *arg) { (void)arg; sched_idle_loop(); }

void sched_init(void) {
    bkl_lock();                     // bundan sonra BSP kernel kodu kilidi tutarak çalışır
    boot_task.id = 0;
    copy_name(boot_task.name, "init");
    boot_task.state = TASK_RUNNING;
    boot_task.stdin_h = boot_task.stdout_h = boot_task.stderr_h = -1;
    boot_task.running_on = 1;
    boot_task.next = &boot_task;
    cpus[0].current = &boot_task;
    cpus[0].slice_left = SCHED_SLICE_TICKS;
    active = true;
    struct task *idle = task_create("idle", idle_fn, NULL, false);
    idle->is_idle = true;
    idle->pin = 1;
    cpus[0].idle = idle;
}

static void list_insert(struct task *t) {
    struct task *cur = me()->current;
    t->next = cur->next;            // listeye çalışan görevden hemen sonra ekle
    cur->next = t;
}

// AP: kilit tutulurken çağrılır. O anki akış (Limine'nin verdiği stack) işlemcinin boşta görevi olur.
void sched_init_ap(int cpu) {
    struct task *t = kzalloc(sizeof *t);
    if (!t) return;
    t->id = next_id++;
    ksnprintf(t->name, sizeof t->name, "idle%d", cpu);
    t->state = TASK_RUNNING;
    t->stdin_h = t->stdout_h = t->stderr_h = -1;
    t->is_idle = true;
    t->pin = cpu + 1;
    t->running_on = cpu + 1;
    t->last_cpu = cpu;
    t->next = boot_task.next;
    boot_task.next = t;
    cpus[cpu].current = cpus[cpu].idle = t;
    cpus[cpu].slice_left = SCHED_SLICE_TICKS;
}

// Boştaki işlemciler kilidi sadece iş varsa dener: bu sayaçlar kilitsiz okunur (yaklaşık olması yeter)
static volatile int nready, nready_ap;     // READY görev sayısı / yardımcı işlemcilerin alabileceği kadarı
static volatile int nready_pinned;         // yardımcı işlemciye sabitlenmiş READY görevler
static volatile uint64_t next_wake = ~0ULL; // en erken uyanacak görevin tick'i

static inline bool ap_ok(struct task *t) { return !t->is_idle && (t->is_user || t->pin > 1); }
static void set_state(struct task *t, enum task_state st) {
    if (t->state == TASK_READY) { nready--; if (ap_ok(t)) nready_ap--; if (t->pin > 1 && !t->is_idle) nready_pinned--; }
    if (st == TASK_READY) { nready++; if (ap_ok(t)) nready_ap++; if (t->pin > 1 && !t->is_idle) nready_pinned++; }
    t->state = st;
}

static struct task *create(const char *name, task_fn fn, void *arg, bool killable, enum task_state st) {
    struct task *t = kzalloc(sizeof *t);
    if (!t) return NULL;
    t->stack = kmalloc(TASK_STACK_SIZE);
    if (!t->stack) { kfree(t); return NULL; }

    // context_switch'in ilk "geri dönüşünde" task_trampoline'a gidecek sahte stack:
    //   [üst-8]  task_trampoline (ret adresi)
    //   [üst-16] rbx  [üst-24] rbp  [üst-32] r12=fn  [üst-40] r13=arg  [üst-48] r14  [üst-56] r15
    uint64_t top = ((uint64_t)t->stack + TASK_STACK_SIZE) & ~0xFULL;
    t->kstack_top = top;
    uint64_t *sp = (uint64_t *)top;
    *--sp = (uint64_t)task_trampoline;
    *--sp = 0;                  // rbx
    *--sp = 0;                  // rbp
    *--sp = (uint64_t)fn;       // r12
    *--sp = (uint64_t)arg;      // r13
    *--sp = 0;                  // r14
    *--sp = 0;                  // r15
    t->rsp = (uint64_t)sp;

    copy_name(t->name, name);
    t->state = TASK_SUSPENDED;
    t->stdin_h = t->stdout_h = t->stderr_h = -1;
    t->killable = killable;
    t->created_tick = timer_ticks();

    uint64_t f = irq_save();
    t->id = next_id++;
    list_insert(t);
    set_state(t, st);
    irq_restore(f);
    return t;
}

// Görev bu işlemcide çalışabilir mi?
static bool allowed(struct task *t, int cpu) {
    if (t->pin) return t->pin == cpu + 1;
    return cpu == 0 || t->is_user;
}

// Geçişten hemen sonra, yeni görevin bağlamında: bırakılan görev artık hiçbir işlemcide değil
void sched_after_switch(void) {
    struct cpu_sched *c = me();
    if (c->prev) { c->prev->running_on = 0; c->prev = NULL; }
}

// Kesmeler kapalı ve çekirdek kilidi tutulurken çağrılmalı.
static void schedule(void) {
    struct cpu_sched *c = me();
    int ci = cpu_id();
    // Kilit için bekleyen başka işlemci varsa kısa süre ona ver (bilet sırası adil). Ölmekte olan
    // görev hâlâ kendi stack'inde: o sırada başka işlemci onu temizlemesin diye o zaman verilmez.
    if (bkl_contended() && c->current->state != TASK_DEAD) {
        bkl_unlock();
        bkl_lock();
    }
    struct task *cur = c->current;
    uint64_t now = timer_ticks();

    // Uyuyanları uyandır, ölüleri (artık hiçbir işlemcide çalışmayan) listeden çıkar
    struct task *prev = cur;
    uint64_t wake = ~0ULL;
    for (struct task *t = cur->next; t != cur; ) {
        struct task *nx = t->next;
        if (t->state == TASK_SLEEPING) {
            if (now >= t->wake_tick) set_state(t, TASK_READY);
            else if (t->wake_tick < wake) wake = t->wake_tick;
        }
        if (t->state == TASK_DEAD && !t->running_on) {
            prev->next = nx;
            kfree(t->env);
            kfree(t->stack);
            kfree(t);
        } else {
            prev = t;
        }
        t = nx;
    }
    if (cur->state == TASK_SLEEPING) {
        if (now >= cur->wake_tick) cur->state = TASK_RUNNING;
        else if (cur->wake_tick < wake) wake = cur->wake_tick;
    }
    next_wake = wake;

    // Sıradaki hazır görev; yoksa mevcut görev (hâlâ çalışabiliyorsa), o da olmazsa boşta görev
    struct task *next = NULL;
    // running_on: görev hâlâ başka bir işlemcide (ör. uyumaya giderken yukarıdaki kilit bırakma
    // anında başka işlemci onu uyandırdı ama henüz stack'inden çıkmadı): seçilmez, iki işlemci
    // aynı stack'te çalışırdı. Bir sonraki tick'te alınır.
    for (struct task *t = cur->next; t != cur; t = t->next)
        if (t->state == TASK_READY && !t->is_idle && !t->running_on && allowed(t, ci)) { next = t; break; }
    if (!next) next = cur->state == TASK_RUNNING && !cur->is_idle && allowed(cur, ci) ? cur : c->idle;

    c->slice_left = SCHED_SLICE_TICKS;
    if (next == cur) {
        cur->state = TASK_RUNNING;
        return;
    }
    if (cur->state == TASK_RUNNING) set_state(cur, TASK_READY);
    set_state(next, TASK_RUNNING);
    next->running_on = ci + 1;
    next->last_cpu = ci;
    c->current = next;
    c->prev = cur;
    c->switches++;
    switches++;
    // Yeni görevin adres alanına geç; kullanıcı programıysa ring 3 kesmeleri onun kernel stack'ine gelsin
    vmm_space_activate(next->space ? next->space : vmm_kernel_space());
    if (next->is_user) gdt_set_kernel_stack(next->kstack_top);
    context_switch(&cur->rsp, next->rsp);
    // Buraya, "cur" görevi yeniden seçildiğinde (belki başka bir işlemcide) dönülür
    sched_after_switch();
}

struct task *task_create(const char *name, task_fn fn, void *arg, bool killable) {
    return create(name, fn, arg, killable, TASK_READY);
}

struct task *task_create_suspended(const char *name, task_fn fn, void *arg, bool killable) {
    return create(name, fn, arg, killable, TASK_SUSPENDED);
}

void task_resume(struct task *t) {
    uint64_t f = irq_save();
    if (t->state == TASK_SUSPENDED) set_state(t, TASK_READY);
    irq_restore(f);
}

// Kesmeler kapalı. Kilit tutulmuyorsa beklemeden denenir; alınamazsa bu tick atlanır
// (aksi halde kilidi tutan işlemci zamanı beklerken iki işlemci birbirini kilitleyebilirdi).
void sched_tick(struct interrupt_frame *f) {
    if (!active) return;
    struct cpu_sched *c = me();
    struct task *cur = c->current;
    if (!cur) return;                       // AP henüz hazır değil
    c->ticks++;
    if (!cur->is_idle) { c->busy++; cur->cpu_ticks++; }
    bool from_user = (f->cs & 3) == 3;
    bool kill = from_user && cur->kill_requested;
    if (cur->is_idle) {
        // Boşta: yapılacak iş yoksa kilide hiç dokunma (uyanacak görev de bu işlemcinin işi
        // sayılır: uyandırma listeyi tarayan işlemcide yapılır)
        bool work = cpu_id() == 0 ? (nready > 0 || timer_ticks() >= next_wake) : nready_ap > 0;
        if (!work) return;
    } else if (--c->slice_left > 0 && !kill) {
        return;
    } else if (!kill && cpu_id() != 0 && nready_pinned == 0 && (nready_ap == 0 || cpus[0].current->is_idle)) {
        // Yardımcı işlemci: sırada bekleyen yok ya da BSP boşta (bekleyeni o alsın; aksi halde
        // yardımcılar aynı anda tick aldığı için işi kendi aralarında döndürür, BSP hep kaybederdi).
        // Uyuyanları uyandırmak BSP'nin işi.
        c->slice_left = SCHED_SLICE_TICKS;
        return;
    }

    bool took = false;
    if (!bkl_mine() && cpu_id() != 0) {
        // Yardımcı işlemci iş varken kilidi bekler (bilet sırasıyla; BSP'nin schedule()'ı bekleyen
        // varsa kilidi bırakır). Kernel görevleri tick anında uyandığı için "dene-al" hep kaybederdi.
        // BSP hiçbir yardımcıyı beklemediği ve zaman sayacı kilitsiz ilerlediği için kilitlenme olmaz.
        bkl_lock();
        took = true;
    } else if (!bkl_mine()) {
        if (!bkl_trylock()) { c->lock_misses++; return; }
        took = true;
    }
    if (kill) process_exit(130);            // Ctrl+C: program ring 3'teyken durdurulur
    schedule();
    // Buraya bu görev yeniden seçilince dönülür: kilidi bu çerçeve aldıysa bırakır
    if (took) bkl_unlock();
}

void task_yield(void) {
    if (!active) return;
    uint64_t f = irq_save();
    schedule();
    irq_restore(f);
}

void task_sleep_ms(uint64_t ms) {
    if (!active) {
        uint64_t end = timer_ticks() + ms * TIMER_HZ / 1000;
        while (timer_ticks() < end) __asm__ volatile ("sti; hlt");
        return;
    }
    uint64_t f = irq_save();
    struct task *cur = me()->current;
    cur->wake_tick = timer_ticks() + (ms * TIMER_HZ + 999) / 1000;
    if (cur->wake_tick < next_wake) next_wake = cur->wake_tick;
    cur->state = TASK_SLEEPING;
    schedule();
    irq_restore(f);
}

// Uyuyan görevi süresini beklemeden hazır yapar (boru verisi geldi gibi olaylar). Kilit tutulurken.
void task_wake(struct task *t) {
    uint64_t f = irq_save();
    if (t && t->state == TASK_SLEEPING) set_state(t, TASK_READY);
    irq_restore(f);
}

void task_exit(void) {
    irq_disable();
    me()->current->state = TASK_DEAD;   // başka bir işlemcinin schedule()'ı belleğini geri verir
    schedule();
    for (;;) __asm__ volatile ("hlt");
}

bool task_kill(uint64_t id) {
    uint64_t f = irq_save();
    struct task *t = &boot_task;
    bool ok = false;
    do {
        if (t->id == id && t->killable && t->state != TASK_DEAD) {
            t->kill_requested = true;
            ok = true;
            break;
        }
        t = t->next;
    } while (t != &boot_task);
    irq_restore(f);
    return ok;
}

int sched_list(struct task_info *out, int max) {
    uint64_t f = irq_save();
    int n = 0;
    // Görevleri id sırasıyla vermek için listeyi boot_task'tan başlat
    struct task *t = &boot_task;
    do {
        if (n < max && t->state != TASK_DEAD) {
            out[n].id = t->id;
            copy_name(out[n].name, t->name);
            out[n].state = t->state;
            out[n].cpu_ticks = t->cpu_ticks;
            out[n].created_tick = t->created_tick;
            out[n].is_user = t->is_user;
            out[n].mem_pages = vmm_space_pages(t->space);   // space'i sıfırlayıp yok eden process_exit kesmeler kapalıyken çalışır
            n++;
        }
        t = t->next;
    } while (t != &boot_task);
    irq_restore(f);
    return n;
}

// Takılma ayıklaması için: görev listesini doğrudan seri porta yazar (kilit almaz, kesme içinden
// çağrılabilir; liste o anda değişiyorsa çıktı tutarsız olabilir). sc = içinde olunan sistem çağrısı.
void sched_debug_dump(void) {
    static const char *st[] = { "hazir", "calisiyor", "uyuyor", "olu", "askida" };
    serial_write("\n--- gorev dokumu (tick ");
    serial_write_dec(timer_ticks());
    serial_write(") ---\n");
    struct task *t = &boot_task;
    int guard = 0;
    do {
        serial_write("  #"); serial_write_dec(t->id);
        serial_write(" "); serial_write(t->name);
        serial_write(" "); serial_write(t->state <= TASK_SUSPENDED ? st[t->state] : "?");
        if (t->state == TASK_SLEEPING) { serial_write(" uyanis="); serial_write_dec(t->wake_tick); }
        if (t->running_on) { serial_write(" cpu="); serial_write_dec((uint64_t)t->running_on - 1); }
        if (t->kill_requested) serial_write(" OLDUR");
        if (t->sc_num) {
            serial_write(" sc="); serial_write_dec((uint64_t)t->sc_num - 1);
            serial_write(" arg="); serial_write_dec(t->sc_arg);
        }
        if (t->is_user) {
            serial_write(" in="); serial_write_dec((uint64_t)(int64_t)t->stdin_h + 1);
            serial_write(" out="); serial_write_dec((uint64_t)(int64_t)t->stdout_h + 1);
        }
        serial_write("\n");
        t = t->next;
    } while (t != &boot_task && ++guard < 512);
    serial_write("--- son ---\n");
}

bool sched_any_cwd(bool (*pred)(void *cwd, void *ctx), void *ctx) {
    uint64_t f = irq_save();
    struct task *t = &boot_task;
    bool found = false;
    do {
        if (t->cwd && t->state != TASK_DEAD && pred(t->cwd, ctx)) { found = true; break; }
        t = t->next;
    } while (t != &boot_task);
    irq_restore(f);
    return found;
}

// BSP her tick'te sorar: yardımcı işlemcilere tick (IPI) gerekiyor mu? Hepsi boştaysa ve alacakları
// iş yoksa uyandırılmazlar (QEMU'da boştaki her uyanış ana makinede işlemci zamanı demek). İş
// hazır olunca bir sonraki tick'te yine IPI gider; gecikme önceki gibi en fazla 1 tick.
bool sched_aps_need_tick(void) {
    if (nready_ap > 0 || nready_pinned > 0) return true;
    for (int i = 1; i < SMP_MAX_CPUS; i++) {
        struct task *t = __atomic_load_n(&cpus[i].current, __ATOMIC_RELAXED);
        if (t && !t->is_idle) return true;
    }
    return false;
}

void sched_cpu_stats(int cpu, struct cpu_stats *out) {
    struct cpu_sched *c = &cpus[cpu];
    out->online = c->current != NULL;
    out->ticks = cpus[0].ticks;     // yardımcılar boştayken tick almaz: geçen zaman BSP'ninkidir
    out->busy = c->busy;
    out->lock_misses = c->lock_misses;
    out->switches = c->switches;
    struct task *t = c->current;
    out->task_id = t ? t->id : 0;
    copy_name(out->task, t ? t->name : "-");
}

void cpu_idle(void) {
    if (active) task_sleep_ms(1);
    else __asm__ volatile ("sti; hlt");
}

// ---- Kilitler ----------------------------------------------------------------

static bool panic_bypass;

void rmutex_lock(struct rmutex *m) {
    if (!active || panic_bypass) return;
    if (m->owner == task_current()) { m->depth++; return; }
    while (__atomic_exchange_n(&m->locked, 1, __ATOMIC_ACQUIRE)) task_yield();
    m->owner = task_current();
    m->depth = 1;
}

void rmutex_unlock(struct rmutex *m) {
    if (!active || panic_bypass) return;
    if (m->owner != task_current()) return;
    if (--m->depth == 0) {
        m->owner = NULL;
        __atomic_store_n(&m->locked, 0, __ATOMIC_RELEASE);
    }
}

static struct rmutex gui_mutex;
void gui_lock(void) { rmutex_lock(&gui_mutex); }
void gui_unlock(void) { rmutex_unlock(&gui_mutex); }
void gui_lock_panic_bypass(void) { panic_bypass = true; }
