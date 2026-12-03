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

#define EFAULT -14   // geçersiz işaretçi
#define EINVAL -22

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
    while (!keyboard_has_key()) {
        check_killed();
        task_sleep_ms(5);
    }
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
    default:             r = EINVAL; break;
    }
    __asm__ volatile ("cli");
    f->rax = (uint64_t)r;
    check_killed();
}
