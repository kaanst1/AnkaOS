// Sistem çağrıları: kullanıcı programlarının kernel'den hizmet istediği tek kapı (int 0x80).
//
// Kural: kullanıcıdan gelen her işaretçi, kernel ona dokunmadan önce vmm_user_ok ile
// doğrulanır (programın kendi, erişilebilir sayfaları mı?). Böylece bir program kernel'e
// "şu kernel adresini oku/yaz" diyemez.
#include <stddef.h>
#include "syscall.h"
#include "process.h"
#include "sched.h"
#include "mm.h"
#include "kprintf.h"
#include "console.h"
#include "keyboard.h"
#include "timer.h"
#include "vfs.h"
#include "rtc.h"
#include "ui.h"
#include "shell.h"
#include "irq.h"

#define EFAULT  -14   // geçersiz işaretçi
#define EINVAL  -22
#define ENOMEM  -12
#define ECHILD  -10
#define EAGAIN  -11
#define ENOKCMD -100

struct anka_dirent {
    char name[64];
    uint32_t type;          // 0 dosya, 1 dizin
    uint32_t reserved;
    uint64_t size;
    uint64_t mtime;         // Unix zamanı
};

struct anka_stat {
    uint32_t type;
    uint32_t reserved;
    uint64_t size;
    uint64_t mtime;
};

struct anka_task {
    uint64_t id;
    char name[24];
    uint32_t state;         // 0 hazır, 1 çalışıyor, 2 uyuyor, 3 bitti, 4 askıda
    uint32_t is_user;
    uint64_t cpu_ms;
};

struct anka_sysinfo {
    uint64_t mem_total, mem_used;
    uint64_t uptime_ms;
    uint64_t tasks;
    char version[16];
};

struct anka_time {
    uint16_t year;
    uint8_t month, day, hour, minute, second, reserved;
};

// Bekleyen sistem çağrıları (tuş, uyku) sonlandırma isteğini burada görür
static void check_killed(void) {
    if (task_current()->kill_requested) process_exit(130);
}

// Kullanıcıdan NUL ile biten metni (en fazla max-1 bayt) güvenle kopyalar
static bool copy_user_string(uint64_t uptr, char *out, size_t max) {
    for (size_t i = 0; i < max; i++) {
        if (!vmm_user_ok(uptr + i, 1, false)) return false;
        out[i] = *(const char *)(uptr + i);
        if (!out[i]) return true;
    }
    return false;   // çok uzun
}

static int64_t sys_write(uint64_t buf, uint64_t len) {
    if (len > 1 << 20 || !vmm_user_ok(buf, len, false)) return EFAULT;
    char chunk[513];
    uint64_t done = 0;
    while (done < len) {
        uint64_t n = len - done < 512 ? len - done : 512;
        // Parça sonunda yarım UTF-8 karakteri bırakma
        if (done + n < len)
            while (n > 1 && (((const uint8_t *)buf)[done + n] & 0xC0) == 0x80) n--;
        for (uint64_t i = 0; i < n; i++) {
            char c = ((const char *)buf)[done + i];
            chunk[i] = c ? c : ' ';
        }
        chunk[n] = '\0';
        kputs(chunk);
        done += n;
    }
    return (int64_t)len;
}

static int64_t sys_read_key(void) {
    bool on = true;
    uint64_t next_blink = timer_ticks() + TIMER_HZ / 2;
    console_set_cursor(true);
    for (;;) {
        check_killed();
        if (keyboard_has_key()) {
            if (ui_terminal_focused()) break;
            keyboard_getkey();          // terminal küçültülmüş: tuş kimseye gitmez
        }
        if (timer_ticks() >= next_blink) {
            on = !on;
            console_set_cursor(on);
            next_blink = timer_ticks() + TIMER_HZ / 2;
        }
        task_sleep_ms(5);
    }
    console_set_cursor(true);
    return keyboard_getkey();
}

static int64_t sys_sleep(uint64_t ms) {
    while (ms > 0) {      // küçük dilimlerle uyu ki Ctrl+C hemen etkili olsun
        check_killed();
        uint64_t step = ms < 20 ? ms : 20;
        task_sleep_ms(step);
        ms -= step;
    }
    return 0;
}

static int64_t sys_file_read(uint64_t upath, uint64_t buf, uint64_t max) {
    char path[VFS_PATH_MAX];
    if (!copy_user_string(upath, path, sizeof path)) return EFAULT;
    if (!vmm_user_ok(buf, max, true)) return EFAULT;
    struct vnode *f;
    int r = vfs_resolve(task_current()->cwd, path, &f);
    if (r != VFS_OK) return r;
    if (f->type != VFS_FILE) return VFS_EISDIR;
    return vfs_read(f, 0, (void *)buf, max);
}

static int64_t sys_file_write(uint64_t upath, uint64_t buf, uint64_t len, uint64_t append) {
    char path[VFS_PATH_MAX];
    if (!copy_user_string(upath, path, sizeof path)) return EFAULT;
    if (len > 16 << 20 || !vmm_user_ok(buf, len, false)) return EFAULT;
    struct vnode *f;
    int r = vfs_create(task_current()->cwd, path, &f);
    if (r != VFS_OK) return r;
    // Kullanıcı belleğinden doğrudan yaz (adres alanı yüklü ve doğrulandı)
    return vfs_write(f, (const void *)buf, len, append != 0);
}

static int64_t sys_sysinfo(uint64_t uptr) {
    if (!vmm_user_ok(uptr, sizeof(struct anka_sysinfo), true)) return EFAULT;
    struct anka_sysinfo *si = (void *)uptr;
    struct pmm_stats p;
    pmm_get_stats(&p);
    struct task_info tasks[32];
    si->mem_total = p.usable_pages * PAGE_SIZE;
    si->mem_used = p.used_pages * PAGE_SIZE;
    si->uptime_ms = timer_ticks() * 1000 / TIMER_HZ;
    si->tasks = (uint64_t)sched_list(tasks, 32);
    const char *v = ANKAOS_VERSION;
    int i = 0;
    for (; v[i] && i < 15; i++) si->version[i] = v[i];
    si->version[i] = '\0';
    return 0;
}

static int64_t sys_time(uint64_t uptr) {
    if (!vmm_user_ok(uptr, sizeof(struct anka_time), true)) return EFAULT;
    struct rtc_time t;
    rtc_read(&t);
    *(struct anka_time *)uptr = (struct anka_time){ t.year, t.month, t.day, t.hour, t.minute, t.second, 0 };
    return 0;
}

// ---- bellek ----------------------------------------------------------------

static int64_t sys_sbrk(int64_t inc) {
    struct task *t = task_current();
    uint64_t old = t->brk_end, new_end = (uint64_t)((int64_t)old + inc);
    if (new_end < t->brk_start || new_end > USER_HEAP_LIMIT) return ENOMEM;
    // Yeni gereken sayfaları eşle (küçülmede sayfalar program bitince geri alınır)
    uint64_t page = (old + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    for (; page < new_end; page += PAGE_SIZE) {
        uint64_t phys = pmm_alloc();
        if (!phys) return ENOMEM;
        uint8_t *p = phys_to_virt(phys);
        for (uint64_t i = 0; i < PAGE_SIZE; i++) p[i] = 0;
        if (!vmm_map_in(t->space, page, phys, PTE_USER | PTE_WRITABLE)) { pmm_free(phys); return ENOMEM; }
    }
    t->brk_end = new_end;
    return (int64_t)old;
}

// ---- süreçler -----------------------------------------------------------------

// Kullanıcının argv dizisini kernel tamponlarına kopyalar
static int copy_user_argv(uint64_t uargv, uint64_t argc, char bufs[][128], char **out) {
    if (argc == 0 || argc > USER_MAX_ARGS || !vmm_user_ok(uargv, argc * 8, false)) return EFAULT;
    for (uint64_t i = 0; i < argc; i++) {
        if (!copy_user_string(((uint64_t *)uargv)[i], bufs[i], 128)) return EFAULT;
        out[i] = bufs[i];
    }
    return 0;
}

static int64_t sys_spawn(uint64_t upath, uint64_t uargv, uint64_t argc) {
    char path[VFS_PATH_MAX];
    char (*bufs)[128] = kmalloc(USER_MAX_ARGS * 128);
    if (!bufs) return ENOMEM;
    char *argv[USER_MAX_ARGS];
    int64_t r = copy_user_string(upath, path, sizeof path) ? copy_user_argv(uargv, argc, bufs, argv) : EFAULT;
    struct proc_status *st = r == 0 ? kzalloc(sizeof *st) : NULL;
    if (r == 0 && !st) r = ENOMEM;
    if (r == 0) {
        st->heap_allocated = true;
        const char *err;
        struct task *self = task_current();
        if (!process_spawn(path, (int)argc, argv, self->cwd, st, &err)) {
            kfree(st);
            r = VFS_ENOENT;
        } else {
            uint64_t fl = irq_save();       // çocuk listesine ekle
            st->next = self->children;
            self->children = st;
            r = (int64_t)st->pid;
            irq_restore(fl);
        }
    }
    kfree(bufs);
    return r;
}

static int64_t sys_wait(uint64_t pid, uint64_t block) {
    struct task *self = task_current();
    struct proc_status **pp = &self->children;
    while (*pp && (*pp)->pid != pid) pp = &(*pp)->next;
    if (!*pp) return ECHILD;
    struct proc_status *st = *pp;
    if (!st->done && !block) return EAGAIN;
    if (!st->done) {
        // Ön plandaki çocuğu bekle: Ctrl+C onu durdurur
        keyboard_take_ctrl_c();
        bool interrupted = false;
        while (!st->done) {
            if (self->kill_requested) { task_kill(pid); process_exit(130); }
            if (!interrupted && keyboard_take_ctrl_c()) { interrupted = true; task_kill(pid); }
            task_sleep_ms(10);
        }
        if (interrupted) keyboard_flush();   // ^C tuşu kabuğun satırına düşmesin
    }
    uint64_t fl = irq_save();
    *pp = st->next;
    irq_restore(fl);
    int code = st->code;
    kfree(st);
    return code;
}

static int64_t sys_ps(uint64_t uptr, uint64_t max) {
    if (max > 64) max = 64;
    if (!vmm_user_ok(uptr, max * sizeof(struct anka_task), true)) return EFAULT;
    struct task_info ti[64];
    int n = sched_list(ti, (int)max);
    struct anka_task *out = (void *)uptr;
    for (int i = 0; i < n; i++) {
        out[i].id = ti[i].id;
        for (int k = 0; k < 24; k++) out[i].name[k] = ti[i].name[k];
        out[i].state = ti[i].state;
        out[i].is_user = ti[i].is_user;
        out[i].cpu_ms = ti[i].cpu_ticks * 1000 / TIMER_HZ;
    }
    return n;
}

// ---- dosya sistemi ---------------------------------------------------------------

static int64_t sys_chdir(uint64_t upath) {
    char path[VFS_PATH_MAX];
    if (!copy_user_string(upath, path, sizeof path)) return EFAULT;
    struct vnode *d;
    int r = vfs_resolve(task_current()->cwd, path, &d);
    if (r != VFS_OK) return r;
    if (d->type != VFS_DIR) return VFS_ENOTDIR;
    task_current()->cwd = d;
    return 0;
}

static int64_t sys_getcwd(uint64_t ubuf, uint64_t size) {
    if (size == 0 || !vmm_user_ok(ubuf, size, true)) return EFAULT;
    char path[VFS_PATH_MAX];
    struct vnode *cwd = task_current()->cwd;
    vfs_path(cwd ? cwd : vfs_root(), path, sizeof path);
    uint64_t i = 0;
    for (; path[i] && i < size - 1; i++) ((char *)ubuf)[i] = path[i];
    ((char *)ubuf)[i] = '\0';
    return (int64_t)i;
}

static int64_t sys_readdir(uint64_t upath, uint64_t ubuf, uint64_t max) {
    char path[VFS_PATH_MAX];
    if (!copy_user_string(upath, path, sizeof path)) return EFAULT;
    if (max > 4096 || !vmm_user_ok(ubuf, max * sizeof(struct anka_dirent), true)) return EFAULT;
    struct vnode *d;
    int r = vfs_resolve(task_current()->cwd, path, &d);
    if (r != VFS_OK) return r;
    if (d->type != VFS_DIR) return VFS_ENOTDIR;
    struct anka_dirent *out = (void *)ubuf;
    uint64_t n = 0;
    for (struct vnode *c = d->first_child; c && n < max; c = c->next_sibling, n++) {
        int k = 0;
        for (; c->name[k] && k < 63; k++) out[n].name[k] = c->name[k];
        out[n].name[k] = '\0';
        out[n].type = c->type == VFS_DIR;
        out[n].size = c->size;
        out[n].mtime = rtc_to_unix(&c->mtime);
    }
    return (int64_t)n;
}

static int64_t sys_stat(uint64_t upath, uint64_t ust) {
    char path[VFS_PATH_MAX];
    if (!copy_user_string(upath, path, sizeof path)) return EFAULT;
    if (!vmm_user_ok(ust, sizeof(struct anka_stat), true)) return EFAULT;
    struct vnode *n;
    int r = vfs_resolve(task_current()->cwd, path, &n);
    if (r != VFS_OK) return r;
    *(struct anka_stat *)ust = (struct anka_stat){ n->type == VFS_DIR, 0, n->size, rtc_to_unix(&n->mtime) };
    return 0;
}

static int64_t sys_mkdir(uint64_t upath, uint64_t parents) {
    char path[VFS_PATH_MAX];
    if (!copy_user_string(upath, path, sizeof path)) return EFAULT;
    return vfs_mkdir(task_current()->cwd, path, parents != 0, NULL);
}

static bool cwd_inside(void *cwd, void *target) { return vfs_is_within(cwd, target); }

static int64_t sys_unlink(uint64_t upath, uint64_t recursive) {
    char path[VFS_PATH_MAX];
    if (!copy_user_string(upath, path, sizeof path)) return EFAULT;
    struct vnode *n;
    int r = vfs_resolve(task_current()->cwd, path, &n);
    if (r != VFS_OK) return r;
    // Herhangi bir programın çalışma dizini (ya da onu içeren dizin) silinemez
    if (n->type == VFS_DIR && sched_any_cwd(cwd_inside, n)) return VFS_EBUSY;
    return vfs_remove(task_current()->cwd, path, recursive != 0, task_current()->cwd);
}

// ---- çekirdek komutları ---------------------------------------------------------

static int64_t sys_kcmd(uint64_t uargv, uint64_t argc) {
    char (*bufs)[128] = kmalloc(USER_MAX_ARGS * 128);
    if (!bufs) return ENOMEM;
    char *argv[USER_MAX_ARGS];
    int64_t r = copy_user_argv(uargv, argc, bufs, argv);
    if (r == 0) r = shell_kernel_command((int)argc, argv) ? 0 : ENOKCMD;
    kfree(bufs);
    return r;
}

static int64_t sys_kcmd_list(uint64_t ubuf, uint64_t size) {
    if (size == 0 || size > 65536 || !vmm_user_ok(ubuf, size, true)) return EFAULT;
    return shell_kernel_command_list((char *)ubuf, (int)size);
}

void syscall_dispatch(struct interrupt_frame *f) {
    // Sistem çağrısı sırasında kesmeler açık olsun: uzun işlerde (dosya, uyku) sistem akmaya devam etsin
    __asm__ volatile ("sti");
    int64_t r;
    switch (f->rax) {
    case SYS_EXIT:       process_exit((int)f->rdi);
    case SYS_WRITE:      r = sys_write(f->rdi, f->rsi); break;
    case SYS_READ_KEY:   r = sys_read_key(); break;
    case SYS_SLEEP:      r = sys_sleep(f->rdi); break;
    case SYS_UPTIME:     r = (int64_t)(timer_ticks() * 1000 / TIMER_HZ); break;
    case SYS_GETPID:     r = (int64_t)task_current()->id; break;
    case SYS_FILE_READ:  r = sys_file_read(f->rdi, f->rsi, f->rdx); break;
    case SYS_FILE_WRITE: r = sys_file_write(f->rdi, f->rsi, f->rdx, f->r10); break;
    case SYS_SYSINFO:    r = sys_sysinfo(f->rdi); break;
    case SYS_SET_COLOR:  console_set_color((uint32_t)f->rdi & 0xFFFFFF); r = 0; break;
    case SYS_TIME:       r = sys_time(f->rdi); break;
    case SYS_KEY_READY:  r = keyboard_has_key(); break;
    case SYS_SBRK:       r = sys_sbrk((int64_t)f->rdi); break;
    case SYS_SPAWN:      r = sys_spawn(f->rdi, f->rsi, f->rdx); break;
    case SYS_WAIT:       r = sys_wait(f->rdi, f->rsi); break;
    case SYS_KILL:       r = task_kill(f->rdi) ? 0 : -1; break;
    case SYS_CHDIR:      r = sys_chdir(f->rdi); break;
    case SYS_GETCWD:     r = sys_getcwd(f->rdi, f->rsi); break;
    case SYS_READDIR:    r = sys_readdir(f->rdi, f->rsi, f->rdx); break;
    case SYS_STAT:       r = sys_stat(f->rdi, f->rsi); break;
    case SYS_MKDIR:      r = sys_mkdir(f->rdi, f->rsi); break;
    case SYS_UNLINK:     r = sys_unlink(f->rdi, f->rsi); break;
    case SYS_PS:         r = sys_ps(f->rdi, f->rsi); break;
    case SYS_KCMD:       r = sys_kcmd(f->rdi, f->rsi); break;
    case SYS_KCMD_LIST:  r = sys_kcmd_list(f->rdi, f->rsi); break;
    default:             r = EINVAL; break;
    }
    __asm__ volatile ("cli");
    f->rax = (uint64_t)r;
    check_killed();
}
