#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <limine.h>
#include "io.h"
#include "serial.h"
#include "settings.h"
#include "gdt.h"
#include "idt.h"
#include "gfx.h"
#include "font.h"
#include "console.h"
#include "kprintf.h"
#include "irq.h"
#include "timer.h"
#include "keyboard.h"
#include "shell.h"
#include "ai.h"
#include "ui.h"
#include "mouse.h"
#include "mm.h"
#include "sched.h"
#include "vfs.h"
#include "pci.h"
#include "ahci.h"
#include "store.h"
#include "fat.h"
#include "smp.h"
#include "usb.h"
#include "nvme.h"
#include "sound.h"
#include "process.h"
#include "net.h"

// ---- Limine istekleri --------------------------------------------------------
// Bootloader bu yapıları kernel imajında bulur ve "response" alanlarını doldurur.

__attribute__((used, section(".limine_requests")))
static volatile uint64_t limine_base_revision[] = LIMINE_BASE_REVISION(6);

__attribute__((used, section(".limine_requests")))
static volatile struct limine_framebuffer_request framebuffer_request = {
    .id = LIMINE_FRAMEBUFFER_REQUEST_ID,
    .revision = 0,
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_memmap_request memmap_request = {
    .id = LIMINE_MEMMAP_REQUEST_ID,
    .revision = 0,
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_hhdm_request hhdm_request = {
    .id = LIMINE_HHDM_REQUEST_ID,
    .revision = 0,
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_rsdp_request rsdp_request = {
    .id = LIMINE_RSDP_REQUEST_ID,
    .revision = 0,
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_module_request module_request = {
    .id = LIMINE_MODULE_REQUEST_ID,
    .revision = 0,
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_mp_request mp_request = {
    .id = LIMINE_MP_REQUEST_ID,
    .revision = 0,
    .flags = 0,
};

__attribute__((used, section(".limine_requests_start")))
static volatile uint64_t limine_requests_start_marker[] = LIMINE_REQUESTS_START_MARKER;

__attribute__((used, section(".limine_requests_end")))
static volatile uint64_t limine_requests_end_marker[] = LIMINE_REQUESTS_END_MARKER;

// ---- Test kancaları (make TEST=pf|gp|de) -------------------------------------

static void trigger_test_exception(void) {
#if defined(ANKA_TEST_pf)
    klog_warn("TEST: page fault tetikleniyor");
    *(volatile uint64_t *)0xdeadbeef000ULL = 42;
#elif defined(ANKA_TEST_gp)
    klog_warn("TEST: general protection tetikleniyor");
    __asm__ volatile ("movw $0x1234, %%ax; movw %%ax, %%ds" : : : "rax");
#elif defined(ANKA_TEST_de)
    klog_warn("TEST: sıfıra bölme tetikleniyor");
    // C'deki 1/x'i GCC bölme komutu olmadan hesaplayabiliyor; doğrudan "div" kullanıyoruz.
    __asm__ volatile ("xorl %%ecx, %%ecx; movl $1, %%eax; xorl %%edx, %%edx; divl %%ecx"
                      : : : "rax", "rcx", "rdx");
#elif defined(ANKA_TEST_console)
    kprintf("[%d] [%5d] [%-5d|] [%05d] [%u] [%x] [%X] [%08x] [%s] [%-6s|] [%c] [%%] [%p]\n",
            -42, 42, 42, -42, 4000000000u, 0xbeef, 0xbeef, 0xff, "anka", "os", 'Z', (void *)0x1000);
    kprintf("[%ld] [%lu] [%llx] [%zu]\n", -9000000000L, 18446744073709551615UL, 0x123456789abcULL, (size_t)7);
    for (int i = 1; i <= 60; i++)
        kprintf("kaydirma testi satir %d\n", i);
#endif
}

// ---- Dosya sistemi: disk varsa diskten, yoksa initrd'den ------------------------

static void load_initrd(void) {
    if (module_request.response && module_request.response->module_count > 0) {
        struct limine_file *m = module_request.response->modules[0];
        int n = vfs_load_tar(m->address, m->size);
        if (n >= 0) klog_ok("Dosya sistemi: initrd'den %d dosya yüklendi (%lu KiB)", n, m->size >> 10);
        else klog_err("initrd okunamadı: %s", vfs_strerror(n));
    } else {
        klog_warn("initrd modülü yok, dosya sistemi boş başlıyor");
    }
}

static void storage_init(void) {
    int devices = pci_scan();
    ahci_init();
    nvme_init();
    if (disk_total()) {
        const struct disk_info *d = disk_get();
        klog_ok("PCI: %d cihaz. Disk: %s, %lu MiB (%s %d)%s", devices, d->model,
                d->sectors * SECTOR_SIZE >> 20, d->bus, d->port,
                disk_total() > 1 ? " + diğer diskler (disk)" : "");
    } else {
        klog_warn("PCI: %d cihaz, disk yok (SATA/NVMe): dosyalar kalıcı değil", devices);
    }

    int files = 0;
    enum store_load_result r = store_load(&files);
    if (r == STORE_LOADED) {
        struct store_info si;
        store_get_info(&si);
        klog_ok("Dosya sistemi: diskten %d dosya yüklendi (görüntü #%lu)", files, si.generation);
        // Sistem dosyaları (programlar, sürüm bilgisi) her açılışta initrd'den tazelenir
        if (module_request.response && module_request.response->module_count > 0) {
            struct limine_file *m = module_request.response->modules[0];
            int nb = vfs_load_tar_prefix(m->address, m->size, "bin/");
            vfs_load_tar_prefix(m->address, m->size, "sistem/");
            klog_ok("Sistem dosyaları initrd'den güncellendi (/bin: %d program)", nb);
        }
    } else {
        if (r == STORE_CORRUPT) klog_warn("Diskteki görüntüler bozuk, initrd kullanılıyor");
        if (r == STORE_FOREIGN) klog_warn("Disk başka veriler içeriyor (AnkaOS diski değil): korumak için hiç yazılmayacak, dosyalar kalıcı değil");
        load_initrd();
    }
    vfs_mkdir(vfs_root(), "/tmp", false, NULL);
    vfs_mkdir(vfs_root(), "/ev", false, NULL);
    settings_load();     // /sistem/ayarlar.txt: duvar kağıdı, ses, klavye, saat farkı

    if (r == STORE_EMPTY) {
        if (store_sync()) klog_ok("Disk ilk kez biçimlendirildi, dosyalar diske yazıldı");
        else klog_err("Disk biçimlendirilemedi");
    }
    // İkinci disk FAT32 ise /fat'e bağla
    if (disk_total() >= 2) {
        int nf = fat_mount(1, "/fat");
        struct fat_info fi;
        fat_get_info(&fi);
        if (nf >= 0) klog_ok("FAT32 disk /fat'e bağlandı: \"%s\", %d dosya, %lu MiB%s", fi.label, nf,
                             (uint64_t)fi.clusters * fi.cluster_bytes >> 20, fi.read_only ? " (salt okunur: gerçek disk)" : "");
        else klog_warn("İkinci disk FAT32 değil, bağlanmadı");
    }
    if (r != STORE_NO_DISK && r != STORE_FOREIGN) {
        task_create("sync", store_task, NULL, false);
        klog_ok("Kalıcılık: değişiklikler 2 sn içinde diske yazılır (hemen: sync)");
    }
}

// ---- Kullanıcı kabuğu: /bin/kabuk (ring 3) ---------------------------------------
// Kabuk kapanırsa ya da çökerse yeniden başlatılır. Hiç başlatılamazsa ya da art arda hızla
// çökerse yedek olarak kernel'in kendi shell'i çalışır.
static void run_user_shell(void) {
    // Zamanlanmış görev servisi (/bin/zamanla -d): bir kez başlatılır, görev yoksa bekler
    static struct proc_status zst;
    struct vnode *zv;
    if (vfs_resolve(vfs_root(), "/bin/zamanla", &zv) == VFS_OK) {
        const char *zerr = NULL;
        char *zargv[] = { "zamanla", "-d" };
        if (!process_spawn("/bin/zamanla", 2, zargv, vfs_root(), &zst, &zerr, NULL, -1, -1))
            klog_warn("zamanla servisi başlatılamadı (%s)", zerr);
    }
    int quick_failures = 0;
    for (bool first = true; ; first = false) {
        struct proc_status st = { 0 };
        const char *err = NULL;
        char *argv[] = { "kabuk" };
        uint64_t started = timer_ticks();
        if (!process_spawn("/bin/kabuk", 1, argv, vfs_root(), &st, &err, NULL, -1, -1)) {
            klog_warn("/bin/kabuk başlatılamadı (%s): çekirdek shell'i kullanılıyor", err);
            kprintf("\n");
            shell_run();
        }
        if (first) klog_ok("Kullanıcı kabuğu başlatıldı (/bin/kabuk, ring 3; açılış %lu ms)\n",
                           started * 1000 / TIMER_HZ);
        while (!st.done) task_sleep_ms(20);

        bool quick = timer_ticks() - started < 2 * TIMER_HZ;
        quick_failures = (st.code != 0 && quick) ? quick_failures + 1 : 0;
        if (quick_failures >= 3) {
            klog_err("kabuk art arda çöktü: çekirdek shell'ine geçiliyor");
            kprintf("\n");
            shell_run();
        }
        console_set_color(0x8D8B85);
        kprintf(st.code == 0 ? "\nkabuk kapandı, yeniden başlatılıyor...\n\n"
                             : "\nkabuk sonlandı (çıkış kodu %d), yeniden başlatılıyor...\n\n", st.code);
        console_set_color(UI_COLOR_TEXT);
    }
}

// ---- Giriş noktası -----------------------------------------------------------

void kmain(void) {
    serial_init();

    if (!LIMINE_BASE_REVISION_SUPPORTED(limine_base_revision)) {
        kprintf("AnkaOS: Limine base revision desteklenmiyor\n");
        hcf();
    }
    if (framebuffer_request.response == NULL || framebuffer_request.response->framebuffer_count < 1) {
        kprintf("AnkaOS: framebuffer yok\n");
        hcf();
    }

    struct limine_framebuffer *fb = framebuffer_request.response->framebuffers[0];
    gfx_init(fb);

    console_set_color(UI_COLOR_ANKA);
    kprintf("AnkaOS v%s\n", ANKAOS_VERSION);
    console_set_color(UI_COLOR_TEXT);
    kprintf("Sıfırdan yazılmış bir x86_64 işletim sistemi.\n\n");

    klog_ok("Framebuffer: %lux%lu, %u bpp", fb->width, fb->height, fb->bpp);

    gdt_init();
    klog_ok("GDT + TSS yüklendi");

    idt_init();
    __asm__ volatile ("int3"); // öz-test: yakalanıp buraya dönebilmeli
    klog_ok("IDT yüklendi, int3 öz-testi geçti");

    if (memmap_request.response == NULL || hhdm_request.response == NULL) {
        klog_err("Limine bellek haritası / HHDM vermedi");
        hcf();
    }
    pmm_init(memmap_request.response, hhdm_request.response->offset);
    vmm_init();
    heap_init();
    struct pmm_stats ps;
    pmm_get_stats(&ps);
    klog_ok("Bellek: %lu MiB kullanılabilir, %lu MiB boş, HHDM %p",
            ps.usable_pages * PAGE_SIZE >> 20, (ps.usable_pages - ps.used_pages) * PAGE_SIZE >> 20,
            (void *)hhdm_request.response->offset);
    {   // heap öz-testi
        uint64_t *a = kmalloc(64), *b = kmalloc(100000);
        bool ok = a && b && vmm_translate((uint64_t)b) != 0;
        if (ok) { a[0] = 0xA5A5; b[12499] = 0x5A5A; ok = a[0] == 0xA5A5 && b[12499] == 0x5A5A; }
        kfree(a);
        kfree(b);
        ok = ok && heap_check();
        if (ok) klog_ok("Kernel heap hazır (kmalloc/kfree öz-testi geçti)");
        else klog_err("Kernel heap öz-testi başarısız");
    }

    vfs_init();

    // Pencere yöneticisi heap'e ihtiyaç duyuyor: buraya kadarki loglar konsolda birikti
    if (ui_init()) klog_ok("Pencere yöneticisi hazır (compositor, %ux%u)", gfx_width(), gfx_height());
    else klog_err("Pencere yöneticisi başlatılamadı (bellek yetersiz?)");

    void *rsdp = rsdp_request.response ? rsdp_request.response->address : NULL;
    if (irq_init(rsdp)) {
        struct irq_info ii;
        irq_info(&ii);
        klog_ok("APIC: Local APIC @ %p, %d I/O APIC, %d CPU (timer -> GSI %u)",
                (void *)ii.lapic_phys, ii.ioapic_count, ii.cpu_count, ii.timer_gsi);
    } else {
        klog_warn("ACPI/APIC bulunamadı, eski PIC kullanılıyor");
    }

    timer_init();
    keyboard_init();
    serial_input_init();
    bool mouse = ui_mouse_init();
    sched_init();      // bu akış (shell) ilk görev olur
    irq_enable();
    timer_sleep_ms(10); // timer gerçekten tıklıyor mu?
    klog_ok("PIT timer: %u Hz, %lu tick sayıldı", TIMER_HZ, timer_ticks());
    klog_ok("PS/2 klavye hazır (düzen: Türkçe Q)");
    if (mouse) klog_ok("PS/2 fare hazır%s (pencereleri sürükle, üst çubuktan uygulama aç)", mouse_has_wheel() ? ", tekerlekli" : "");
    else klog_warn("PS/2 fare bulunamadı");

    smp_init(mp_request.response);
    if (smp_cpu_count() > 1) klog_ok("Çok çekirdek: %d işlemci çalışıyor (programlar tüm çekirdeklerde paralel)", smp_cpu_count());

    task_create("ui", ui_task, NULL, false);
    klog_ok("Zamanlayıcı: kesintili round-robin, %d ms dilim (görevler: ps)", SCHED_SLICE_TICKS * 1000 / TIMER_HZ);

    ai_init();

    storage_init();      // PCI taraması burada yapılır
    if (!usb_init()) klog_warn("USB (xHCI) denetleyici bulunamadı");
    if (sound_init()) {
        struct sound_info si;
        sound_get_info(&si);
        klog_ok("Ses: Intel HDA, %s, %s (pin %d -> DAC %d), 48 kHz stereo", si.codec, si.pin_kind, si.out_nid, si.dac_nid);
    } else {
        klog_warn("Ses kartı (Intel HDA) bulunamadı");
    }

    if (net_init()) {
        char ip[16], gw[16];
        net_format_ip(net_cfg.ip, ip);
        net_format_ip(net_cfg.gateway, gw);
        klog_ok("Ağ: %s, IP %s (DHCP), ağ geçidi %s", net_cfg.nic_name, ip, gw);
    } else if (net_cfg.nic_name[0]) {
        klog_warn("Ağ: %s bulundu ama DHCP cevap vermedi (ag yenile)", net_cfg.nic_name);
    } else {
        klog_warn("Ağ kartı bulunamadı");
    }
    const char *mark = ai_describe();
    if (mark) klog_ok("Mark (ANKA) erişilebilir: %s", mark);
    else klog_warn("Mark'a şu an ulaşılamıyor (mark komutu her seferinde yeniden dener)");

    trigger_test_exception();

    run_user_shell();
}
