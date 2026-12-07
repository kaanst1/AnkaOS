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
    volatile bool wake_on_child;    // çocuk bekliyor: bir çocuğu bitince uykusu kesilir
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
    int stderr_h;                   // -1: ekran, -2: stdout neredeyse orası (2>&1), aksi halde pipe handle'ı
    char *env;                      // ortam değişkenleri: "AD=değer\0AD2=...\0" (kmalloc), çocuklar kopyalar
    uint32_t env_len;               // env'in bayt uzunluğu (son girdinin NUL'u dahil)
    // Çok çekirdek
    bool is_idle;                   // işlemcinin boşta görevi (seçimde atlanır)
    int pin;                        // 0: herhangi, n: sadece n-1 numaralı işlemcide çalışır
    volatile int running_on;        // 0: çalışmıyor, n: n-1 numaralı işlemcide çalışıyor
    int last_cpu;
    // Hata ayıklama (Ctrl+\ ile seri porta görev dökümü): şu an içinde olunan sistem çağrısı
    int sc_num;                     // 0: yok, n: n-1 numaralı çağrı
    uint64_t sc_arg;                // ilk argümanı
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
    struct task *parent;            // çocuk bitince uyandırılacak ebeveyn (wake_on_child ise)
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
void task_wake(struct task *t);     // uyuyan görevi hemen hazır yap (bekleme süresi dolmadan)
void task_exit(void) __attribute__((noreturn));
bool task_kill(uint64_t id);        // kill_requested işaretler; false: yok veya öldürülemez
struct interrupt_frame;
// Zamanlayıcı tick'i (BSP: PIT kesmesi, AP'ler: BSP'nin yolladığı IPI). Çekirdek kilidini
// beklemez: alamazsa bu tick'i atlar.
void sched_tick(struct interrupt_frame *f);
bool sched_aps_need_tick(void);    // boştaki yardımcı işlemcilere tick IPI'si gerekmez
void sched_init_ap(int cpu);        // AP: o anki akışı işlemcinin boşta görevi yapar
void sched_idle_loop(void) __attribute__((noreturn));

// Büyük çekirdek kilidi (BKL): kernel kodu aynı anda tek işlemcide çalışır; kullanıcı programları
// (ring 3) tüm işlemcilerde paralel çalışır. Kesme/sistem çağrısı girişinde alınır, ring 3'e
// dönüşte ve boşta beklerken bırakılır. Görev değişimi her zaman kilit tutulurken olur.
void bkl_lock(void);
bool bkl_trylock(void);
void bkl_unlock(void);
bool bkl_mine(void);

struct cpu_stats { uint64_t ticks, busy, lock_misses, switches; uint64_t task_id; char task[24]; bool online; };
void sched_cpu_stats(int cpu, struct cpu_stats *out);

// ps için anlık görüntü
struct task_info {
    uint64_t id;
    char name[24];
    enum task_state state;
    uint64_t cpu_ticks, created_tick;
    bool is_user;
    uint64_t mem_pages;             // kullanıcı adres alanının sayfaları (kernel görevi: 0)
};
int sched_list(struct task_info *out, int max);
void sched_debug_dump(void);        // tüm görevleri seri porta yazar (kilitsiz; Ctrl+\ ile)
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
