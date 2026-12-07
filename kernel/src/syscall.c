// Sistem çağrıları: kullanıcı programlarının kernel'den hizmet istediği tek kapı (int 0x80).
//
// Kural: kullanıcıdan gelen her işaretçi, kernel ona dokunmadan önce vmm_user_ok ile
// doğrulanır (programın kendi, erişilebilir sayfaları mı?). Böylece bir program kernel'e
// "şu kernel adresini oku/yaz" diyemez.
#include <stddef.h>
#include "syscall.h"
#include "process.h"
#include "sched.h"
#include "smp.h"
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
#include "handle.h"
#include "uwin.h"
#include "net.h"
#include "sound.h"
#include "settings.h"
#include "memops.h"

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
    uint64_t mem_kb;
};

struct anka_sysinfo {
    uint64_t mem_total, mem_used;
    uint64_t uptime_ms;
    uint64_t tasks;
    char version[16];
    uint64_t cpus;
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

// stream 0: standart çıktı, 2: standart hata (varsayılan ekran; kabuk 2> ile pipe'a, 2>&1 ile stdout'a yönlendirebilir)
static int64_t sys_write(uint64_t buf, uint64_t len, uint64_t stream) {
    if (len > 1 << 20 || !vmm_user_ok(buf, len, false)) return EFAULT;
    struct task *t = task_current();
    if (stream == 2 && t->stderr_h >= 0) {
        struct handle *h = handle_get(t, t->stderr_h, H_PIPE_W);
        return h ? pipe_write(h->obj, (const void *)buf, len) : EBADF;
    }
    if (stream == 2 && t->stderr_h == -2) stream = 0;           // 2>&1
    if (t->stdout_h >= 0 && stream != 2) {                     // çıktı bir pipe'a yönlendirilmiş
        struct handle *h = handle_get(t, t->stdout_h, H_PIPE_W);
        return h ? pipe_write(h->obj, (const void *)buf, len) : EBADF;
    }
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
            // Öndeki pencere bir programınsa tuşlar ona aittir: UI görevi yönlendirir, dokunma.
            // Değilse (terminal küçültülmüş) tuş kimseye gitmez.
            if (!uwin_focused_takes_keys()) keyboard_getkey();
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
    si->cpus = (uint64_t)smp_cpu_count();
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
static int copy_user_argv(uint64_t uargv, uint64_t argc, char bufs[][USER_ARG_MAX], char **out) {
    if (argc == 0 || argc > USER_MAX_ARGS || !vmm_user_ok(uargv, argc * 8, false)) return EFAULT;
    for (uint64_t i = 0; i < argc; i++) {
        if (!copy_user_string(((uint64_t *)uargv)[i], bufs[i], USER_ARG_MAX)) return EFAULT;
        out[i] = bufs[i];
    }
    return 0;
}

static int64_t sys_spawn(uint64_t upath, uint64_t uargv, uint64_t argc, uint64_t in_p1, uint64_t out_p1) {
    char path[VFS_PATH_MAX];
    char (*bufs)[USER_ARG_MAX] = kmalloc(USER_MAX_ARGS * USER_ARG_MAX);
    if (!bufs) return ENOMEM;
    char *argv[USER_MAX_ARGS];
    int64_t r = copy_user_string(upath, path, sizeof path) ? copy_user_argv(uargv, argc, bufs, argv) : EFAULT;
    struct proc_status *st = r == 0 ? kzalloc(sizeof *st) : NULL;
    if (r == 0 && !st) r = ENOMEM;
    if (r == 0) {
        st->heap_allocated = true;
        const char *err;
        struct task *self = task_current();
        st->parent = self;
        // stdin/stdout handle+1 olarak gelir (0 = klavye/ekran)
        if (!process_spawn(path, (int)argc, argv, self->cwd, st, &err, self, (int)in_p1 - 1, (int)out_p1 - 1)) {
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
            self->wake_on_child = true;          // çocuk bitince hemen uyan (10 ms: Ctrl+C yoklaması)
            if (!st->done) task_sleep_ms(10);
            self->wake_on_child = false;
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

// En fazla ms uyur; bitmiş (beklenmemiş) bir çocuk varsa ya da uykuda biri biterse hemen döner.
// Birden çok çocuğu birlikte bekleyen kabuk (boru hattı) yoklama aralığı yerine bunu kullanır.
static int64_t sys_child_wait(uint64_t ms) {
    struct task *self = task_current();
    if (ms > 1000) ms = 1000;
    for (struct proc_status *c = self->children; c; c = c->next) if (c->done) return 1;
    self->wake_on_child = true;
    task_sleep_ms(ms);
    self->wake_on_child = false;
    for (struct proc_status *c = self->children; c; c = c->next) if (c->done) return 1;
    return 0;
}

// ---- sistem panosu (tüm programlar ortak: Düzenle, Börü, kabuk, tut) ----
#define CLIP_MAX (1u << 20)
static char *clip_buf;
static uint64_t clip_len;

static int64_t sys_clip_set(uint64_t buf, uint64_t len) {
    if (len > CLIP_MAX) return ENOMEM;
    if (!vmm_user_ok(buf, len, false)) return EFAULT;
    char *n = len ? kmalloc(len) : NULL;
    if (len && !n) return ENOMEM;
    if (len) memcpy(n, (const void *)buf, len);
    kfree(clip_buf);
    clip_buf = n;
    clip_len = len;
    return 0;
}

static int64_t sys_clip_get(uint64_t buf, uint64_t max) {
    uint64_t n = clip_len < max ? clip_len : max;
    if (!vmm_user_ok(buf, n, true)) return EFAULT;
    if (n) memcpy((void *)buf, clip_buf, n);
    return (int64_t)clip_len;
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
        out[i].mem_kb = ti[i].mem_pages * 4;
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

// kcmd sırasında çekirdek komutunun çıktısı (kprintf) çağıranın stdout pipe'ına gider
static struct task *redirect_task;

static bool kcmd_redirect(const char *s) {
    struct task *t = task_current();
    if (t != redirect_task || t->stdout_h < 0) return false;
    struct handle *h = handle_get(t, t->stdout_h, H_PIPE_W);
    if (!h) return false;
    size_t n = 0;
    while (s[n]) n++;
    pipe_write(h->obj, s, n);
    return true;
}

static int64_t sys_kcmd(uint64_t uargv, uint64_t argc) {
    char (*bufs)[USER_ARG_MAX] = kmalloc(USER_MAX_ARGS * USER_ARG_MAX);
    if (!bufs) return ENOMEM;
    char *argv[USER_MAX_ARGS];
    int64_t r = copy_user_argv(uargv, argc, bufs, argv);
    if (r == 0) {
        struct task *t = task_current();
        if (t->stdout_h >= 0) { redirect_task = t; kprintf_redirect = kcmd_redirect; }
        r = shell_kernel_command((int)argc, argv) ? 0 : ENOKCMD;
        if (redirect_task == t) { kprintf_redirect = NULL; redirect_task = NULL; }
    }
    kfree(bufs);
    return r;
}

static int64_t sys_kcmd_list(uint64_t ubuf, uint64_t size) {
    if (size == 0 || size > 65536 || !vmm_user_ok(ubuf, size, true)) return EFAULT;
    return shell_kernel_command_list((char *)ubuf, (int)size);
}

// ---- ağ (soketler) ve pipe'lar -----------------------------------------------------

struct anka_netinfo {
    uint8_t up, configured, mac[6];
    uint32_t ip, mask, gateway, dns;
    uint64_t rx_packets, tx_packets;
    uint64_t rx_bytes, tx_bytes, rx_dropped;
    char nic_name[32];                  // "" = ağ kartı yok
};

static int64_t sys_lookup(uint64_t uhost, uint64_t uip) {
    char host[128];
    if (!copy_user_string(uhost, host, sizeof host)) return EFAULT;
    if (!vmm_user_ok(uip, 4, true)) return EFAULT;
    ip4_t ip;
    if (!net_cfg.configured || !net_lookup(host, &ip)) return -1;
    *(uint32_t *)uip = ip;
    return 0;
}

static int64_t sys_connect(uint64_t ip, uint64_t port, uint64_t timeout) {
    if (!net_cfg.configured || port == 0 || port > 65535) return -1;
    if (timeout == 0 || timeout > 30000) timeout = 5000;
    struct tcp_conn *c = tcp_connect((ip4_t)ip, (uint16_t)port, timeout);
    if (!c) return -1;
    int h = handle_alloc(task_current(), H_TCP, c);
    if (h < 0) tcp_close(c);
    return h;
}

static int64_t sys_send(uint64_t h, uint64_t buf, uint64_t len) {
    struct handle *e = handle_get(task_current(), (int)h, H_TCP);
    if (!e) return EBADF;
    if (len > 1 << 20 || !vmm_user_ok(buf, len, false)) return EFAULT;
    return tcp_send(e->obj, (const void *)buf, len) ? (int64_t)len : -1;
}

static int64_t sys_recv(uint64_t h, uint64_t buf, uint64_t max, uint64_t timeout) {
    struct handle *e = handle_get(task_current(), (int)h, H_TCP);
    if (!e) return EBADF;
    if (max > 1 << 20) max = 1 << 20;                  // büyük tampon hata değil: en fazla 1 MiB okunur
    if (!vmm_user_ok(buf, max, true)) return EFAULT;
    // Küçük dilimlerle bekle ki Ctrl+C / kill hemen etkili olsun
    for (uint64_t waited = 0; ; waited += 100) {
        check_killed();
        int64_t r = tcp_recv(e->obj, (void *)buf, max, 100);
        if (r != -2 || waited + 100 >= timeout) return r;
    }
}

static int64_t sys_pipe(uint64_t uends) {
    if (!vmm_user_ok(uends, 8, true)) return EFAULT;
    struct task *t = task_current();
    struct pipe *p = pipe_create();
    if (!p) return ENOMEM;
    int r = handle_alloc(t, H_PIPE_R, p);
    if (r < 0) { kfree(p); return r; }
    int w = handle_alloc(t, H_PIPE_W, p);
    if (w < 0) { handle_close(t, r); return w; }   // okuma ucu kapanınca pipe da silinir
    ((int *)uends)[0] = r;
    ((int *)uends)[1] = w;
    return 0;
}

static int64_t sys_read(int64_t h, uint64_t buf, uint64_t max, uint64_t nonblock) {
    if (max > 1 << 20 || !vmm_user_ok(buf, max, true)) return EFAULT;
    struct task *t = task_current();
    if (h < 0) {
        if (t->stdin_h < 0) return 0;          // stdin klavye: boru yoksa EOF
        h = t->stdin_h;
    }
    struct handle *e = handle_get(t, (int)h, H_PIPE_R);
    if (!e) return EBADF;
    int64_t r = pipe_read(e->obj, (void *)buf, max, nonblock != 0);
    check_killed();
    return r;
}

// ---- ortam değişkenleri (görev başına; process_spawn çocuğa kopyalar) ----------------
#define ENV_MAX      8192
#define ENV_NAME_MAX 64
#define ENV_VAL_MAX  1024

static size_t slen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }

// "ad=" ile başlayan girdinin konumu, yoksa -1
static int64_t env_find(struct task *t, const char *name) {
    size_t nl = slen(name);
    for (uint32_t i = 0; i < t->env_len; ) {
        const char *e = t->env + i;
        size_t el = slen(e);
        if (el > nl && e[nl] == '=' && !__builtin_memcmp(e, name, nl)) return i;
        i += (uint32_t)el + 1;
    }
    return -1;
}

static bool env_name_ok(const char *n) {
    if (!*n) return false;
    for (; *n; n++) if (*n == '=' || (unsigned char)*n <= ' ') return false;
    return true;
}

static int64_t sys_getenv(uint64_t uname, uint64_t ubuf, uint64_t size) {
    struct task *t = task_current();
    char name[ENV_NAME_MAX];
    if (uname && !copy_user_string(uname, name, sizeof name)) return EFAULT;
    if (size && !vmm_user_ok(ubuf, size, true)) return EFAULT;
    char *out = (char *)ubuf;
    if (!uname || !name[0]) {                       // tüm blok (sığdığı kadar), toplam uzunluk döner
        for (uint64_t i = 0; i < t->env_len && i < size; i++) out[i] = t->env[i];
        return t->env_len;
    }
    int64_t at = env_find(t, name);
    if (at < 0) return VFS_ENOENT;
    const char *v = t->env + at + slen(name) + 1;
    size_t vl = slen(v);
    if (size) {
        size_t n = vl < size - 1 ? vl : size - 1;
        __builtin_memcpy(out, v, n);
        out[n] = '\0';
    }
    return (int64_t)vl;
}

static int64_t sys_setenv(uint64_t uname, uint64_t uvalue) {
    struct task *t = task_current();
    char name[ENV_NAME_MAX];
    if (!copy_user_string(uname, name, sizeof name)) return EFAULT;
    if (!env_name_ok(name)) return EINVAL;
    char *value = NULL;
    if (uvalue) {
        value = kmalloc(ENV_VAL_MAX);
        if (!value) return ENOMEM;
        if (!copy_user_string(uvalue, value, ENV_VAL_MAX)) { kfree(value); return EFAULT; }
    }
    // Yeni blok: eski girdiler (bu ad hariç) + yeni girdi
    size_t nl = slen(name), vl = value ? slen(value) : 0;
    int64_t at = env_find(t, name);
    size_t old_entry = at >= 0 ? slen(t->env + at) + 1 : 0;
    size_t new_len = t->env_len - old_entry + (value ? nl + 1 + vl + 1 : 0);
    if (new_len > ENV_MAX) { kfree(value); return ENOMEM; }
    char *nb = new_len ? kmalloc(new_len) : NULL;
    if (new_len && !nb) { kfree(value); return ENOMEM; }
    size_t w = 0;
    for (uint32_t i = 0; i < t->env_len; i++) {
        if (at >= 0 && i >= (uint64_t)at && i < (uint64_t)at + old_entry) continue;
        nb[w++] = t->env[i];
    }
    if (value) {
        __builtin_memcpy(nb + w, name, nl); w += nl;
        nb[w++] = '=';
        __builtin_memcpy(nb + w, value, vl); w += vl;
        nb[w++] = '\0';
    }
    char *old = t->env;
    t->env = nb;
    t->env_len = (uint32_t)w;
    kfree(old);
    kfree(value);
    return 0;
}

static int64_t sys_set_stderr(int64_t h) {
    struct task *t = task_current();
    if (h >= 0 && !handle_get(t, (int)h, H_PIPE_W)) return EBADF;
    int prev = t->stderr_h;
    t->stderr_h = h < -2 ? -1 : (int)h;
    return prev;                    // önceki değer: kabuk geri yükler
}

static int64_t sys_set_stdin(int64_t h) {
    struct task *t = task_current();
    if (h >= 0 && !handle_get(t, (int)h, H_PIPE_R)) return EBADF;
    int prev = t->stdin_h;
    t->stdin_h = h < 0 ? -1 : (int)h;
    return prev;                    // önceki değer: kabuk geri yükler
}

static int64_t sys_set_stdout(int64_t h) {
    struct task *t = task_current();
    if (h >= 0 && !handle_get(t, (int)h, H_PIPE_W)) return EBADF;
    int prev = t->stdout_h;
    t->stdout_h = h < 0 ? -1 : (int)h;
    return prev;
}

static int64_t sys_netinfo(uint64_t u) {
    if (!vmm_user_ok(u, sizeof(struct anka_netinfo), true)) return EFAULT;
    struct anka_netinfo *n = (void *)u;
    n->up = net_cfg.up;
    n->configured = net_cfg.configured;
    for (int i = 0; i < 6; i++) n->mac[i] = net_cfg.mac[i];
    n->ip = net_cfg.ip; n->mask = net_cfg.mask; n->gateway = net_cfg.gateway; n->dns = net_cfg.dns;
    n->rx_packets = net_cfg.rx_packets; n->tx_packets = net_cfg.tx_packets;
    n->rx_bytes = net_cfg.rx_bytes; n->tx_bytes = net_cfg.tx_bytes; n->rx_dropped = net_cfg.rx_dropped;
    for (size_t i = 0; i < sizeof n->nic_name; i++) n->nic_name[i] = i < sizeof net_cfg.nic_name - 1 ? net_cfg.nic_name[i] : 0;
    n->nic_name[sizeof n->nic_name - 1] = 0;
    return 0;
}

// ---- rastgelelik (TLS anahtarları için) -----------------------------------------
// İşlemcide RDRAND varsa donanım rastgele sayı üreteci kullanılır. Yoksa TSC (zaman sayacı) ve
// tick'lerin splitmix64 ile karıştırılması: TAHMİN EDİLEBİLİR olabilir, sadece yedek.

static int rdrand_state = -1;     // -1 bilinmiyor, 0 yok, 1 var

static bool have_rdrand(void) {
    if (rdrand_state < 0) {
        uint32_t a, b, c, d;
        __asm__ volatile ("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
        rdrand_state = (c >> 30) & 1;
    }
    return rdrand_state == 1;
}

static uint64_t mix_state;
static uint64_t splitmix(uint64_t x) {
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

static uint64_t random64(bool *hw) {
    if (have_rdrand()) {
        for (int tries = 0; tries < 10; tries++) {
            uint64_t v;
            uint8_t ok;
            __asm__ volatile ("rdrand %0; setc %1" : "=r"(v), "=qm"(ok));
            if (ok) { *hw = true; return v; }
        }
    }
    *hw = false;
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    mix_state = splitmix(mix_state ^ ((uint64_t)hi << 32 | lo) ^ (timer_ticks() << 17));
    return mix_state;
}

// Ses: 0 ton (frekans, ms, ses | dalga<<8, gecikme ms)
//      1 PCM (işaretçi, bayt, örnekleme hızı, bit | kanal<<8 | ses<<16)
static int64_t sys_sound(uint64_t op, uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
    switch (op) {
    case 0: return sound_tone((uint32_t)a, (uint32_t)b, (uint32_t)(c & 0xFF), (int)((c >> 8) & 0xFF), (uint32_t)d) ? 0 : -1;
    case 1:
        if (b > 16u << 20 || !vmm_user_ok(a, b, false)) return EFAULT;
        return sound_pcm((const void *)a, (uint32_t)b, (uint32_t)c, (int)(d & 0xFF), (int)((d >> 8) & 0xFF),
                         (uint32_t)((d >> 16) & 0xFF)) ? 0 : -1;
    case 2: sound_stop(); return 0;
    case 3: return sound_pcm_pending_ms();
    case 4: return sound_ready();
    }
    return -1;
}

static void copy_str(char *dst, const char *src, size_t n) {
    size_t i = 0;
    for (; src[i] && i + 1 < n; i++) dst[i] = src[i];
    dst[i] = 0;
}

static int64_t sys_setting(uint64_t op, uint64_t a, uint64_t b, uint64_t c) {
    char key[32], val[32];
    switch (op) {
    case 0:
        if (!copy_user_string(a, key, sizeof key) || c == 0 || c > 4096 || !vmm_user_ok(b, c, true)) return EFAULT;
        return settings_get(key, (char *)b, c) ? 0 : -1;
    case 1:
        if (!copy_user_string(a, key, sizeof key) || !copy_user_string(b, val, sizeof val)) return EFAULT;
        return settings_set(key, val);
    case 2: {
        if (!vmm_user_ok(b, sizeof(struct anka_setting), true)) return EFAULT;
        const char *k, *v, *d, *ch;
        if (!settings_entry((int)a, &k, &v, &d, &ch)) return -1;
        struct anka_setting *o = (struct anka_setting *)b;
        copy_str(o->key, k, sizeof o->key);
        copy_str(o->value, v, sizeof o->value);
        copy_str(o->desc, d, sizeof o->desc);
        copy_str(o->choices, ch, sizeof o->choices);
        return 0;
    }
    }
    return EINVAL;
}

static int64_t sys_random(uint64_t ubuf, uint64_t len) {
    if (len > 4096 || !vmm_user_ok(ubuf, len, true)) return EFAULT;
    bool hw = true;
    for (uint64_t i = 0; i < len; i += 8) {
        bool h;
        uint64_t v = random64(&h);
        hw = hw && h;
        for (uint64_t k = 0; k < 8 && i + k < len; k++) ((uint8_t *)ubuf)[i + k] = (uint8_t)(v >> (8 * k));
    }
    return hw ? 1 : 0;
}

// ---- pencereler ----------------------------------------------------------------

static int64_t sys_win_create(uint64_t w, uint64_t h, uint64_t utitle) {
    char title[40];
    if (!copy_user_string(utitle, title, sizeof title)) return EFAULT;
    struct uwin *u = uwin_create(task_current(), (int64_t)w, (int64_t)h, title);
    if (!u) return EINVAL;
    int hd = handle_alloc(task_current(), H_WINDOW, u);
    if (hd < 0) uwin_destroy(u);
    return hd;
}

static int64_t sys_win_draw(uint64_t h, uint64_t upx, uint64_t w, uint64_t hh) {
    struct handle *e = handle_get(task_current(), (int)h, H_WINDOW);
    if (!e) return EBADF;
    if (w > 1200 || hh > 740 || !vmm_user_ok(upx, w * hh * 4, false)) return EFAULT;
    return uwin_draw(e->obj, (const uint32_t *)upx, (int64_t)w, (int64_t)hh) ? 0 : EINVAL;
}

static int64_t sys_win_event(uint64_t h, uint64_t uev, uint64_t timeout) {
    struct handle *e = handle_get(task_current(), (int)h, H_WINDOW);
    if (!e) return EBADF;
    if (!vmm_user_ok(uev, sizeof(struct uwin_event), true)) return EFAULT;
    if (timeout > 60000) timeout = 60000;
    struct uwin_event ev;
    int r = uwin_next_event(e->obj, &ev, timeout);
    if (r) *(struct uwin_event *)uev = ev;
    check_killed();
    return r;
}

// Kernel'in ortak yapılarına dokunmayan sık çağrılar çekirdek kilidi alınmadan cevaplanır: dört
// çekirdek aynı anda sistem çağrısı yapınca tek kilit darboğaz oluyordu. true: işlendi (sonuç rax'ta).
bool syscall_lockfree(struct interrupt_frame *f) {
    switch (f->rax) {
    case SYS_UPTIME:     f->rax = timer_ticks() * 1000 / TIMER_HZ; return true;   // sayaç kilitsiz artar
    case SYS_GETPID:     f->rax = task_current()->id; return true;                // bu çekirdeğin görevi
    case SYS_STDOUT_TTY: f->rax = task_current()->stdout_h < 0; return true;
    case SYS_KEY_READY:  f->rax = keyboard_has_key(); return true;               // tek yazar / tek okur halka
    }
    return false;
}

void syscall_dispatch(struct interrupt_frame *f) {
    // Sistem çağrısı sırasında kesmeler açık olsun: uzun işlerde (dosya, uyku) sistem akmaya devam etsin
    __asm__ volatile ("sti");
    int64_t r;
    struct task *self = task_current();
    self->sc_num = (int)f->rax + 1;
    self->sc_arg = f->rdi;
    switch (f->rax) {
    case SYS_EXIT:       process_exit((int)f->rdi);
    case SYS_WRITE:      r = sys_write(f->rdi, f->rsi, f->rdx); break;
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
    case SYS_SPAWN:      r = sys_spawn(f->rdi, f->rsi, f->rdx, f->r10, f->r8); break;
    case SYS_WAIT:       r = sys_wait(f->rdi, f->rsi); break;
    case SYS_CHILD_WAIT: r = sys_child_wait(f->rdi); break;
    case SYS_CLIP_SET:   r = sys_clip_set(f->rdi, f->rsi); break;
    case SYS_CLIP_GET:   r = sys_clip_get(f->rdi, f->rsi); break;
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
    case SYS_LOOKUP:     r = sys_lookup(f->rdi, f->rsi); break;
    case SYS_CONNECT:    r = sys_connect(f->rdi, f->rsi, f->rdx); break;
    case SYS_SEND:       r = sys_send(f->rdi, f->rsi, f->rdx); break;
    case SYS_RECV:       r = sys_recv(f->rdi, f->rsi, f->rdx, f->r10); break;
    case SYS_CLOSE:      r = handle_close(task_current(), (int)f->rdi); break;
    case SYS_PIPE:       r = sys_pipe(f->rdi); break;
    case SYS_READ:       r = sys_read((int64_t)f->rdi, f->rsi, f->rdx, f->r10); break;
    case SYS_SET_STDOUT: r = sys_set_stdout((int64_t)f->rdi); break;
    case SYS_CTRL_C:     r = keyboard_take_ctrl_c(); break;
    case SYS_NETINFO:    r = sys_netinfo(f->rdi); break;
    case SYS_RANDOM:     r = sys_random(f->rdi, f->rsi); break;
    case SYS_WIN_CREATE: r = sys_win_create(f->rdi, f->rsi, f->rdx); break;
    case SYS_WIN_DRAW:   r = sys_win_draw(f->rdi, f->rsi, f->rdx, f->r10); break;
    case SYS_WIN_EVENT:  r = sys_win_event(f->rdi, f->rsi, f->rdx); break;
    case SYS_STDOUT_TTY: r = task_current()->stdout_h < 0; break;
    case SYS_STDIN_TTY:  r = task_current()->stdin_h < 0; break;
    case SYS_SET_STDIN:  r = sys_set_stdin((int64_t)f->rdi); break;
    case SYS_SOUND:      r = sys_sound(f->rdi, f->rsi, f->rdx, f->r10, f->r8); break;
    case SYS_SET_STDERR: r = sys_set_stderr((int64_t)f->rdi); break;
    case SYS_GETENV:     r = sys_getenv(f->rdi, f->rsi, f->rdx); break;
    case SYS_SETENV:     r = sys_setenv(f->rdi, f->rsi); break;
    case SYS_SETTING:    r = sys_setting(f->rdi, f->rsi, f->rdx, f->r10); break;
    default:             r = EINVAL; break;
    }
    __asm__ volatile ("cli");
    self->sc_num = 0;
    f->rax = (uint64_t)r;
    check_killed();
}
