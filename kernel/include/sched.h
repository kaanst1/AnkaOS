#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

enum task_state { TASK_READY, TASK_RUNNING, TASK_SLEEPING, TASK_DEAD, TASK_SUSPENDED };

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
    uint64_t kstack_top;            // kernel stack'inin tepesi (ring 3'ten kesmede TSS.rsp0)
    uint64_t space;                 // adres alanı (CR3); 0 = kernel'in
    bool is_user;                   // ring 3'te çalışan bir program mı
    void *cwd;                      // programın çalışma dizini (struct vnode *)
    struct proc_status *status;     // program bitince çıkış kodu buraya yazılır (bekleyen ebeveyn için)
    struct proc_status *children;   // bu programın başlattığı (henüz beklenmemiş) çocuklar
    uint64_t brk_start, brk_end;    // kullanıcı heap'i (sbrk)
    struct handle *handles;         // açık soket/pipe tablosu (kullanıcı programları; handle.c)
    int stdin_h, stdout_h;          // -1: klavye/ekran, aksi halde handle numarası
    struct task *next;              // dairesel görev listesi
};

typedef void (*task_fn)(void *arg);

// Bir programın durum kaydı: ebeveyn wait ile çıkış kodunu okur. Ebeveyn önce biterse kayıt
// "sahipsiz" kalır ve çocuk bitince kendisi serbest bırakır.
struct proc_status {
    uint64_t pid;
    int code;
    volatile bool done;
    bool orphaned;
    bool heap_allocated;            // kfree edilebilir mi (kernel shell'inki stack'te)
    struct proc_status *next;       // ebeveynin çocuk listesi
};

#define SCHED_SLICE_TICKS 10        // bir görev en fazla 10 ms kesintisiz çalışır

void sched_init(void);              // mevcut akışı (kmain/shell) ilk görev yapar
bool sched_active(void);
struct task *task_create(const char *name, task_fn fn, void *arg, bool killable);
struct task *task_current(void);
// Askıda oluşturur: alanlar doldurulduktan sonra task_resume ile başlatılır
struct task *task_create_suspended(const char *name, task_fn fn, void *arg, bool killable);
void task_resume(struct task *t);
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
    bool is_user;
};
int sched_list(struct task_info *out, int max);
uint64_t sched_switch_count(void);
// Herhangi bir görevin çalışma dizini pred'i sağlıyor mu?
bool sched_any_cwd(bool (*pred)(void *cwd, void *ctx), void *ctx);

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
