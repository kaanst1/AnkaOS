#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

enum task_state { TASK_READY, TASK_RUNNING, TASK_SLEEPING, TASK_DEAD };

struct task {
    uint64_t rsp;                   // kaydedilmiş stack işaretçisi (switch.S kullanır)
    uint64_t id;
    char name[24];
    enum task_state state;
    uint64_t wake_tick;             // SLEEPING ise uyanacağı tick
    uint64_t cpu_ticks;             // çalıştığı toplam süre (tick)
    uint64_t created_tick;
    volatile bool kill_requested;   // görev kendisi kontrol edip çıkar (işbirlikçi sonlandırma)
    bool killable;
    void *stack;
    struct task *next;              // dairesel görev listesi
};

typedef void (*task_fn)(void *arg);

#define SCHED_SLICE_TICKS 10        // bir görev en fazla 10 ms kesintisiz çalışır

void sched_init(void);              // mevcut akışı (kmain/shell) ilk görev yapar
bool sched_active(void);
struct task *task_create(const char *name, task_fn fn, void *arg, bool killable);
struct task *task_current(void);
void task_yield(void);
void task_sleep_ms(uint64_t ms);
void task_exit(void) __attribute__((noreturn));
bool task_kill(uint64_t id);        // kill_requested işaretler; false: yok veya öldürülemez
void sched_tick(void);              // timer kesmesinden çağrılır

// ps için anlık görüntü
struct task_info {
    uint64_t id;
    char name[24];
    enum task_state state;
    uint64_t cpu_ticks, created_tick;
};
int sched_list(struct task_info *out, int max);
uint64_t sched_switch_count(void);

// Özyinelemeli mutex: aynı görev iç içe alabilir; doluysa bekleyen görev CPU'yu bırakır.
struct rmutex {
    volatile int locked;
    struct task *owner;
    int depth;
};
void rmutex_lock(struct rmutex *m);
void rmutex_unlock(struct rmutex *m);

// GUI kilidi: konsol, pencere yöneticisi ve ekran çizimi tek seferde tek görev tarafından
// yapılabilir. Özyinelemeli (aynı görev iç içe alabilir); doluysa bekleyen görev CPU'yu bırakır.
void gui_lock(void);
void gui_unlock(void);
void gui_lock_panic_bypass(void);   // panik anında kilitleri yok say
