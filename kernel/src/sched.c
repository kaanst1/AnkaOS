// Görev zamanlayıcı: kesintili (preemptive) round-robin.
//
// Her görevin kendi stack'i var. Timer kesmesi her tick'te sched_tick'i çağırır;
// çalışan görev zaman dilimini (10 ms) doldurunca, ya da boşta görev çalışırken
// uyuması biten biri varsa, schedule() sıradaki hazır göreve geçer.
// Görevler task_sleep_ms / task_yield ile CPU'yu gönüllü de bırakabilir.
// Tek işlemci: kritik bölümler kesmeler kapatılarak korunur.
#include "sched.h"
#include "irq.h"
#include "timer.h"
#include "mm.h"
#include "kprintf.h"
#include "gdt.h"

extern void context_switch(uint64_t *old_rsp, uint64_t new_rsp);
extern void task_trampoline(void);

#define TASK_STACK_SIZE (32 * 1024)

static struct task boot_task;       // kmain'in akışı (shell), kendi stack'i Limine'den
static struct task *current;
static struct task *idle_task;
static bool active;
static uint64_t next_id = 1;
static int slice_left = SCHED_SLICE_TICKS;
static uint64_t switches;

static void copy_name(char *dst, const char *src) {
    int i = 0;
    for (; src[i] && i < 23; i++) dst[i] = src[i];
    dst[i] = '\0';
}

bool sched_active(void) { return active; }
struct task *task_current(void) { return current; }
uint64_t sched_switch_count(void) { return switches; }

static void idle_fn(void *arg) {
    (void)arg;
    for (;;) __asm__ volatile ("sti; hlt");
}

void sched_init(void) {
    boot_task.id = 0;
    copy_name(boot_task.name, "init");
    boot_task.state = TASK_RUNNING;
    boot_task.stdin_h = boot_task.stdout_h = -1;
    boot_task.next = &boot_task;
    current = &boot_task;
    active = true;
    idle_task = task_create("idle", idle_fn, NULL, false);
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
    t->state = st;
    t->stdin_h = t->stdout_h = -1;
    t->killable = killable;
    t->created_tick = timer_ticks();

    uint64_t f = irq_save();
    t->id = next_id++;
    t->next = current->next;    // listeye çalışan görevden hemen sonra ekle
    current->next = t;
    irq_restore(f);
    return t;
}

// Kesmeler kapalıyken çağrılmalı.
static void schedule(void) {
    uint64_t now = timer_ticks();

    // Uyuyanları uyandır, ölüleri listeden çıkarıp belleklerini geri ver
    struct task *prev = current;
    for (struct task *t = current->next; t != current; ) {
        struct task *nx = t->next;
        if (t->state == TASK_SLEEPING && now >= t->wake_tick) t->state = TASK_READY;
        if (t->state == TASK_DEAD) {
            prev->next = nx;
            kfree(t->stack);
            kfree(t);
        } else {
            prev = t;
        }
        t = nx;
    }
    if (current->state == TASK_SLEEPING && now >= current->wake_tick) current->state = TASK_RUNNING;

    // Sıradaki hazır görev (boşta görev hariç); yoksa mevcut görev, o da olmazsa boşta görev
    struct task *next = NULL;
    for (struct task *t = current->next; t != current; t = t->next)
        if (t->state == TASK_READY && t != idle_task) { next = t; break; }
    if (!next) next = current->state == TASK_RUNNING && current != idle_task ? current : idle_task;

    slice_left = SCHED_SLICE_TICKS;
    if (next == current) {
        current->state = TASK_RUNNING;
        return;
    }
    struct task *old = current;
    if (old->state == TASK_RUNNING) old->state = TASK_READY;
    next->state = TASK_RUNNING;
    current = next;
    switches++;
    // Yeni görevin adres alanına geç; kullanıcı programıysa ring 3 kesmeleri onun kernel stack'ine gelsin
    vmm_space_activate(next->space ? next->space : vmm_kernel_space());
    if (next->is_user) gdt_set_kernel_stack(next->kstack_top);
    context_switch(&old->rsp, next->rsp);
    // Buraya, "old" görevi yeniden seçildiğinde dönülür
}

struct task *task_create(const char *name, task_fn fn, void *arg, bool killable) {
    return create(name, fn, arg, killable, TASK_READY);
}

struct task *task_create_suspended(const char *name, task_fn fn, void *arg, bool killable) {
    return create(name, fn, arg, killable, TASK_SUSPENDED);
}

void task_resume(struct task *t) {
    uint64_t f = irq_save();
    if (t->state == TASK_SUSPENDED) t->state = TASK_READY;
    irq_restore(f);
}

void sched_tick(void) {
    if (!active) return;
    current->cpu_ticks++;
    // Boşta görev çalışıyorsa her tick'te, yoksa dilim dolunca yeniden planla
    if (current == idle_task || --slice_left <= 0) schedule();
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
    current->wake_tick = timer_ticks() + (ms * TIMER_HZ + 999) / 1000;
    current->state = TASK_SLEEPING;
    schedule();
    irq_restore(f);
}

void task_exit(void) {
    irq_disable();
    current->state = TASK_DEAD;   // bir sonraki schedule() belleğini geri verir
    schedule();
    for (;;) __asm__ volatile ("hlt");
}

bool task_kill(uint64_t id) {
    uint64_t f = irq_save();
    struct task *t = current;
    bool ok = false;
    do {
        if (t->id == id && t->killable && t->state != TASK_DEAD) {
            t->kill_requested = true;
            ok = true;
            break;
        }
        t = t->next;
    } while (t != current);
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
            n++;
        }
        t = t->next;
    } while (t != &boot_task);
    irq_restore(f);
    return n;
}

bool sched_any_cwd(bool (*pred)(void *cwd, void *ctx), void *ctx) {
    uint64_t f = irq_save();
    struct task *t = current;
    bool found = false;
    do {
        if (t->cwd && t->state != TASK_DEAD && pred(t->cwd, ctx)) { found = true; break; }
        t = t->next;
    } while (t != current);
    irq_restore(f);
    return found;
}

void cpu_idle(void) {
    if (active) task_sleep_ms(1);
    else __asm__ volatile ("sti; hlt");
}

// ---- Kilitler ----------------------------------------------------------------

static bool panic_bypass;

void rmutex_lock(struct rmutex *m) {
    if (!active || panic_bypass) return;
    if (m->owner == current) { m->depth++; return; }
    while (__atomic_exchange_n(&m->locked, 1, __ATOMIC_ACQUIRE)) task_yield();
    m->owner = current;
    m->depth = 1;
}

void rmutex_unlock(struct rmutex *m) {
    if (!active || panic_bypass) return;
    if (m->owner != current) return;
    if (--m->depth == 0) {
        m->owner = NULL;
        __atomic_store_n(&m->locked, 0, __ATOMIC_RELEASE);
    }
}

static struct rmutex gui_mutex;
void gui_lock(void) { rmutex_lock(&gui_mutex); }
void gui_unlock(void) { rmutex_unlock(&gui_mutex); }
void gui_lock_panic_bypass(void) { panic_bypass = true; }
