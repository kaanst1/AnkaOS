// FAT32 sürücüsü: ikinci diski /fat dizinine bağlar.
//
// Okuma: BPB, FAT tablosu, küme zincirleri, uzun dosya adları (LFN, UCS-2 -> UTF-8), tarih/saat.
//   Bağlarken tüm ağaç RAM dosya sistemine yüklenir.
// Yazma (bilinçli sadeleştirme): /fat altında değişiklik olunca birimin dizinleri ve dosyaları
//   baştan, ardışık kümelere, geçerli bir FAT32 olarak yeniden yazılır (LFN + 8.3 kısa ad, "." ve "..",
//   iki FAT kopyası, FSInfo). Küçük birimler için basit ve Mac/Windows ile uyumlu; büyük birimlerde
//   yavaş ve yazma sırasında güç kesilirse birim bozulabilir (artımlı yazma ileride).
#include <stddef.h>
#include "fat.h"
#include "ahci.h"
#include "vfs.h"
#include "mm.h"
#include "rtc.h"
#include "sched.h"
#include "kprintf.h"
#include "gfx.h"

#define EOC 0x0FFFFFFF

static struct {
    bool mounted;
    int disk;
    uint32_t bps, spc, reserved, nfats, fat_size, root_cluster, fsinfo_sector, total_sectors;
    uint32_t first_data, cluster_count, cluster_bytes;
    char label[12];
    struct vnode *root;              // /fat
    uint32_t *fat;                   // FAT tablosu (bellekte)
    volatile bool dirty;
    bool read_only;                  // gerçek disk: birimi yeniden yazmak veri kaybettirebilir
    uint64_t syncs, used_clusters;
} fs;

static struct rmutex fat_mutex;

static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t u32(const uint8_t *p) { return (uint32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24); }
static void w16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void w32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }

static uint64_t cluster_lba(uint32_t c) { return fs.first_data + (uint64_t)(c - 2) * fs.spc; }

// ---- okuma -------------------------------------------------------------------

// Bir küme zincirinin tamamını (en fazla max bayt) okur; heap tamponu döner
static uint8_t *read_chain(uint32_t c, uint64_t max, uint64_t *out_len) {
    uint64_t cap = fs.cluster_bytes * 4, len = 0;
    uint8_t *buf = kmalloc(cap);
    if (!buf) return NULL;
    for (uint32_t guard = 0; c >= 2 && c < 0x0FFFFFF8 && len < max && guard < fs.cluster_count; guard++) {
        if (len + fs.cluster_bytes > cap) {
            uint8_t *nb = krealloc(buf, cap * 2);
            if (!nb) break;
            buf = nb;
            cap *= 2;
        }
        if (!disk_read_n(fs.disk, cluster_lba(c), fs.spc, buf + len)) break;
        len += fs.cluster_bytes;
        c = fs.fat[c] & 0x0FFFFFFF;
    }
    *out_len = len < max ? len : max;
    return buf;
}

static void fat_time(uint16_t date, uint16_t time, struct rtc_time *t) {
    t->year = (uint16_t)(1980 + (date >> 9));
    t->month = (uint8_t)((date >> 5) & 15);
    t->day = (uint8_t)(date & 31);
    t->hour = (uint8_t)(time >> 11);
    t->minute = (uint8_t)((time >> 5) & 63);
    t->second = (uint8_t)((time & 31) * 2);
    if (!t->month) t->month = 1;
    if (!t->day) t->day = 1;
}

static uint8_t lfn_checksum(const uint8_t *short_name) {
    uint8_t sum = 0;
    for (int i = 0; i < 11; i++) sum = (uint8_t)(((sum & 1) << 7) + (sum >> 1) + short_name[i]);
    return sum;
}

static int load_dir(uint32_t cluster, struct vnode *dir, int depth) {
    if (depth > 16) return 0;
    uint64_t len;
    uint8_t *data = read_chain(cluster, 1 << 20, &len);
    if (!data) return 0;
    int files = 0;
    uint16_t lfn[260];
    int lfn_max = 0;
    uint8_t lfn_sum = 0;
    for (uint64_t off = 0; off + 32 <= len; off += 32) {
        uint8_t *e = data + off;
        if (e[0] == 0) break;                          // dizin sonu
        if (e[0] == 0xE5) { lfn_max = 0; continue; }   // silinmiş
        if (e[11] == 0x0F) {                           // uzun ad parçası
            int seq = (e[0] & 0x1F) - 1;
            if (seq < 0 || seq >= 20) continue;
            if (e[0] & 0x40) { lfn_max = (seq + 1) * 13; lfn_sum = e[13]; for (int i = 0; i < 260; i++) lfn[i] = 0; }
            static const int pos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
            for (int i = 0; i < 13; i++) lfn[seq * 13 + i] = u16(e + pos[i]);
            continue;
        }
        if (e[11] & 0x08) { lfn_max = 0; continue; }   // birim etiketi
        if (e[0] == '.') { lfn_max = 0; continue; }    // "." ve ".."

        char name[VFS_NAME_MAX + 1];
        size_t n = 0;
        if (lfn_max && lfn_sum == lfn_checksum(e)) {
            for (int i = 0; i < lfn_max && lfn[i] && lfn[i] != 0xFFFF; i++) {   // UCS-2 -> UTF-8
                uint16_t c = lfn[i];
                if (c < 0x80) { if (n < VFS_NAME_MAX) name[n++] = (char)c; }
                else if (c < 0x800) { if (n + 2 <= VFS_NAME_MAX) { name[n++] = (char)(0xC0 | (c >> 6)); name[n++] = (char)(0x80 | (c & 0x3F)); } }
                else if (n + 3 <= VFS_NAME_MAX) { name[n++] = (char)(0xE0 | (c >> 12)); name[n++] = (char)(0x80 | ((c >> 6) & 0x3F)); name[n++] = (char)(0x80 | (c & 0x3F)); }
            }
        } else {                                        // 8.3 ad; küçük harf bayrakları (bayt 12)
            bool lower_base = e[12] & 0x08, lower_ext = e[12] & 0x10;
            for (int i = 0; i < 8 && e[i] != ' '; i++) name[n++] = (char)(lower_base && e[i] >= 'A' && e[i] <= 'Z' ? e[i] + 32 : e[i]);
            if (e[8] != ' ') {
                name[n++] = '.';
                for (int i = 8; i < 11 && e[i] != ' '; i++) name[n++] = (char)(lower_ext && e[i] >= 'A' && e[i] <= 'Z' ? e[i] + 32 : e[i]);
            }
        }
        name[n] = '\0';
        lfn_max = 0;
        if (!n) continue;

        uint32_t first = (uint32_t)u16(e + 20) << 16 | u16(e + 26);
        uint32_t size = u32(e + 28);
        struct rtc_time mt;
        fat_time(u16(e + 24), u16(e + 22), &mt);
        if (e[11] & 0x10) {
            struct vnode *d;
            if (vfs_mkdir(dir, name, false, &d) == VFS_OK) {
                files += load_dir(first, d, depth + 1);
                d->mtime = mt;
            }
        } else {
            struct vnode *f;
            if (vfs_create(dir, name, &f) != VFS_OK) continue;
            if (size && first >= 2) {
                uint64_t got;
                uint8_t *content = read_chain(first, size, &got);
                if (content) { vfs_write(f, content, got, false); kfree(content); }
            }
            f->mtime = mt;
            files++;
        }
    }
    kfree(data);
    return files;
}

static void on_change(struct vnode *n) {
    if (fs.mounted && n && vfs_is_within(n, fs.root)) fs.dirty = true;
}

int fat_mount(int disk, const char *path) {
    uint8_t *bs = kmalloc(512);
    if (!bs) return -1;
    if (!disk_read_n(disk, 0, 1, bs)) { kfree(bs); return -1; }
    bool fat32 = bs[510] == 0x55 && bs[511] == 0xAA && bs[82] == 'F' && bs[83] == 'A' && bs[84] == 'T' &&
                 bs[85] == '3' && bs[86] == '2';
    if (!fat32 || u16(bs + 11) != 512) { kfree(bs); return -2; }
    fs.disk = disk;
    fs.bps = 512;
    fs.spc = bs[13];
    fs.reserved = u16(bs + 14);
    fs.nfats = bs[16];
    fs.total_sectors = u16(bs + 19) ? u16(bs + 19) : u32(bs + 32);
    fs.fat_size = u32(bs + 36);
    fs.root_cluster = u32(bs + 44);
    fs.fsinfo_sector = u16(bs + 48);
    for (int i = 0; i < 11; i++) fs.label[i] = (char)bs[71 + i];
    int ll = 11;
    while (ll > 0 && fs.label[ll - 1] == ' ') ll--;
    fs.label[ll] = '\0';
    kfree(bs);
    fs.first_data = fs.reserved + fs.nfats * fs.fat_size;
    fs.cluster_count = (fs.total_sectors - fs.first_data) / fs.spc;
    fs.cluster_bytes = fs.spc * 512;

    fs.fat = kmalloc((uint64_t)fs.fat_size * 512);
    if (!fs.fat || !disk_read_n(disk, fs.reserved, fs.fat_size, fs.fat)) return -1;

    if (vfs_mkdir(vfs_root(), path, false, &fs.root) != VFS_OK && vfs_resolve(vfs_root(), path, &fs.root) != VFS_OK)
        return -1;
    int files = load_dir(fs.root_cluster, fs.root, 0);
    fs.used_clusters = 0;
    for (uint32_t c = 2; c < fs.cluster_count + 2; c++) if (fs.fat[c] & 0x0FFFFFFF) fs.used_clusters++;
    // GÜVENLİK: "yeniden yazarak yazma" sadece QEMU'nun sanal diskinde; gerçek bir FAT diskte salt okunur
    const char *model = disk_get_n(disk)->model;
    fs.read_only = true;
    static const char *const virt[] = { "QEMU HARDDISK", "QEMU NVMe Ctrl" };
    for (int k = 0; k < 2; k++) {
        const char *q = virt[k];
        int i = 0;
        while (q[i] && model[i] == q[i]) i++;
        if (!q[i] && !model[i]) fs.read_only = false;
    }
    fs.mounted = true;
    fs.dirty = false;
    vfs_set_change_hook(on_change);
    return files;
}

// ---- yazma (birimi yeniden yaz) ------------------------------------------------

struct plan { struct vnode *node; uint32_t first, clusters; };
static struct plan *plans;
static int nplans, plan_cap;
static uint32_t next_cluster;

static int name_units(const char *s) {   // UCS-2 birim sayısı
    int n = 0;
    while (*s) { utf8_next(&s); n++; }
    return n;
}

static uint32_t dir_entries(struct vnode *d, bool is_root) {
    uint32_t n = is_root ? (fs.label[0] ? 1 : 0) : 2;     // kök: birim etiketi girdisi; alt dizin: . ve ..
    for (struct vnode *c = d->first_child; c; c = c->next_sibling) n += (uint32_t)(name_units(c->name) + 12) / 13 + 1;
    return n;
}

static bool add_plan(struct vnode *node, uint32_t clusters) {
    if (nplans == plan_cap) {
        int nc = plan_cap ? plan_cap * 2 : 128;
        struct plan *np = krealloc(plans, (uint64_t)nc * sizeof *np);
        if (!np) return false;
        plans = np;
        plan_cap = nc;
    }
    plans[nplans++] = (struct plan){ node, clusters ? next_cluster : 0, clusters };
    next_cluster += clusters;
    return next_cluster <= fs.cluster_count + 2;
}

static struct plan *plan_of(struct vnode *n) {
    for (int i = 0; i < nplans; i++) if (plans[i].node == n) return &plans[i];
    return NULL;
}

static bool plan_tree(struct vnode *d, bool is_root) {
    uint32_t bytes = dir_entries(d, is_root) * 32;
    uint32_t cl = (bytes + fs.cluster_bytes - 1) / fs.cluster_bytes;
    if (!add_plan(d, cl ? cl : 1)) return false;
    for (struct vnode *c = d->first_child; c; c = c->next_sibling) {
        if (c->type == VFS_DIR) { if (!plan_tree(c, false)) return false; }
        else if (!add_plan(c, (uint32_t)((c->size + fs.cluster_bytes - 1) / fs.cluster_bytes))) return false;
    }
    return true;
}

static void fat_datetime(const struct rtc_time *t, uint16_t *date, uint16_t *time) {
    *date = (uint16_t)(((t->year >= 1980 ? t->year - 1980 : 0) << 9) | (t->month << 5) | t->day);
    *time = (uint16_t)((t->hour << 11) | (t->minute << 5) | (t->second / 2));
}

// 8.3 kısa ad: "TEMEL~N.UZN" (dizin içinde sıra numarasıyla benzersiz)
static void make_short(const char *name, int seq, uint8_t out[11]) {
    for (int i = 0; i < 11; i++) out[i] = ' ';
    const char *dot = NULL;
    for (const char *p = name; *p; p++) if (*p == '.') dot = p;
    if (dot == name) dot = NULL;                       // ".gizli" gibi adlarda uzantı yok
    char tail[8];
    int tl = (int)ksnprintf(tail, sizeof tail, "~%d", seq);
    int base_max = 8 - tl, b = 0;
    for (const char *p = name; *p && p != dot && b < base_max; p++) {
        char c = *p;
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) out[b++] = (uint8_t)c;
        else if ((unsigned char)c < 0x80 && c != ' ' && c != '.') out[b++] = '_';
    }
    if (b == 0) out[b++] = 'X';
    for (int i = 0; i < tl; i++) out[b + i] = (uint8_t)tail[i];
    if (dot) {
        int e = 0;
        for (const char *p = dot + 1; *p && e < 3; p++) {
            char c = *p;
            if (c >= 'a' && c <= 'z') c = (char)(c - 32);
            if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) out[8 + e++] = (uint8_t)c;
        }
    }
}

static void put_short(uint8_t *e, const uint8_t name[11], uint8_t attr, uint32_t cluster, uint32_t size,
                      const struct rtc_time *t) {
    for (int i = 0; i < 32; i++) e[i] = 0;
    for (int i = 0; i < 11; i++) e[i] = name[i];
    e[11] = attr;
    uint16_t d, tm;
    fat_datetime(t, &d, &tm);
    w16(e + 14, tm); w16(e + 16, d); w16(e + 18, d);   // oluşturma, erişim
    w16(e + 20, (uint16_t)(cluster >> 16));
    w16(e + 22, tm); w16(e + 24, d);                    // değiştirme
    w16(e + 26, (uint16_t)cluster);
    w32(e + 28, size);
}

static uint8_t *write_lfn(uint8_t *e, const char *name, const uint8_t short_name[11]) {
    uint16_t units[260];
    int n = 0;
    for (const char *p = name; *p && n < 255; ) { uint32_t c = utf8_next(&p); units[n++] = c > 0xFFFF ? '?' : (uint16_t)c; }
    int count = (n + 12) / 13;
    uint8_t sum = lfn_checksum(short_name);
    static const int pos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
    for (int k = count; k >= 1; k--) {                 // son parça önce yazılır
        for (int i = 0; i < 32; i++) e[i] = 0;
        e[0] = (uint8_t)(k | (k == count ? 0x40 : 0));
        e[11] = 0x0F;
        e[13] = sum;
        for (int i = 0; i < 13; i++) {
            int idx = (k - 1) * 13 + i;
            uint16_t v = idx < n ? units[idx] : idx == n ? 0x0000 : 0xFFFF;
            w16(e + pos[i], v);
        }
        e += 32;
    }
    return e;
}

static bool write_dir(struct vnode *d, uint32_t parent_cluster, bool is_root) {
    struct plan *p = plan_of(d);
    uint64_t bytes = (uint64_t)p->clusters * fs.cluster_bytes;
    uint8_t *buf = kzalloc(bytes);
    if (!buf) return false;
    uint8_t *e = buf;
    static const uint8_t DOT[11] = { '.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ' };
    static const uint8_t DOTDOT[11] = { '.', '.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ' };
    if (is_root && fs.label[0]) {          // birim etiketi (önyükleme sektöründekiyle aynı olmalı)
        uint8_t lab[11];
        for (int i = 0; i < 11; i++) lab[i] = ' ';
        for (int i = 0; i < 11 && fs.label[i]; i++) lab[i] = (uint8_t)fs.label[i];
        put_short(e, lab, 0x08, 0, 0, &d->mtime);
        e += 32;
    }
    if (!is_root) {
        put_short(e, DOT, 0x10, p->first, 0, &d->mtime); e += 32;
        put_short(e, DOTDOT, 0x10, parent_cluster == fs.root_cluster ? 0 : parent_cluster, 0, &d->mtime); e += 32;
    }
    int seq = 1;
    for (struct vnode *c = d->first_child; c; c = c->next_sibling) {
        uint8_t sn[11];
        make_short(c->name, seq++, sn);
        e = write_lfn(e, c->name, sn);
        struct plan *cp = plan_of(c);
        put_short(e, sn, c->type == VFS_DIR ? 0x10 : 0x20, cp->first, c->type == VFS_DIR ? 0 : (uint32_t)c->size, &c->mtime);
        e += 32;
    }
    bool ok = disk_write_n(fs.disk, cluster_lba(p->first), (uint32_t)(p->clusters * fs.spc), buf);
    kfree(buf);
    for (struct vnode *c = d->first_child; c && ok; c = c->next_sibling) {
        struct plan *cp = plan_of(c);
        if (c->type == VFS_DIR) ok = write_dir(c, p->first, false);
        else if (cp->clusters) {
            uint64_t sz = (uint64_t)cp->clusters * fs.cluster_bytes;
            uint8_t *data = kzalloc(sz);
            if (!data) return false;
            vfs_read(c, 0, data, c->size);
            ok = disk_write_n(fs.disk, cluster_lba(cp->first), (uint32_t)(cp->clusters * fs.spc), data);
            kfree(data);
        }
    }
    return ok;
}

int fat_sync(void) {
    if (!fs.mounted) return -1;
    if (fs.read_only) { fs.dirty = false; return -3; }
    rmutex_lock(&fat_mutex);
    fs.dirty = false;                       // yazarken gelen değişiklikler bir sonraki tura kalır
    nplans = 0;
    next_cluster = fs.root_cluster;         // kök dizin eski yerinde (genelde 2) başlar
    int r = 0;
    if (!plan_tree(fs.root, true)) { r = -2; goto out; }   // sığmıyor

    if (!write_dir(fs.root, 0, true)) { r = -1; goto out; }

    // FAT: ayrılan her zincir ardışık; son küme EOC
    for (uint32_t c = 0; c < fs.fat_size * 128; c++) fs.fat[c] = 0;
    fs.fat[0] = 0x0FFFFFF8;
    fs.fat[1] = EOC;
    fs.used_clusters = 0;
    for (int i = 0; i < nplans; i++) {
        struct plan *p = &plans[i];
        for (uint32_t k = 0; k < p->clusters; k++)
            fs.fat[p->first + k] = k + 1 < p->clusters ? p->first + k + 1 : EOC;
        fs.used_clusters += p->clusters;
    }
    for (uint32_t f = 0; f < fs.nfats; f++)
        if (!disk_write_n(fs.disk, fs.reserved + f * fs.fat_size, fs.fat_size, fs.fat)) { r = -1; goto out; }

    // FSInfo: boş küme sayısı ve sonraki boş küme ipucu
    if (fs.fsinfo_sector && fs.fsinfo_sector != 0xFFFF) {
        uint8_t *fi = kmalloc(512);
        if (fi && disk_read_n(fs.disk, fs.fsinfo_sector, 1, fi) && u32(fi) == 0x41615252) {
            w32(fi + 488, (uint32_t)(fs.cluster_count - fs.used_clusters));
            w32(fi + 492, next_cluster);
            disk_write_n(fs.disk, fs.fsinfo_sector, 1, fi);
        }
        kfree(fi);
    }
    fs.syncs++;
out:
    rmutex_unlock(&fat_mutex);
    return r;
}

bool fat_dirty(void) { return fs.mounted && fs.dirty && !fs.read_only; }

void fat_get_info(struct fat_info *out) {
    *out = (struct fat_info){
        .mounted = fs.mounted, .disk = fs.disk, .cluster_bytes = fs.cluster_bytes,
        .clusters = fs.cluster_count, .used_clusters = fs.used_clusters, .syncs = fs.syncs, .dirty = fs.dirty,
        .read_only = fs.read_only,
    };
    for (int i = 0; i < 12; i++) out->label[i] = fs.label[i];
}
