// RAM dosya sistemi: dizin ağacı ve dosya içerikleri heap'te.
// Açılışta initrd (ustar arşivi) buraya açılır. Görevler arası güvenlik için tek bir mutex.
#include "vfs.h"
#include "mm.h"
#include "sched.h"

static struct vnode root;
static struct rmutex fs_mutex;
static volatile uint64_t generation;   // her değişiklikte artar

uint64_t vfs_generation(void) { return generation; }

static void (*change_hook)(struct vnode *n);
void vfs_set_change_hook(void (*hook)(struct vnode *n)) { change_hook = hook; }
static void changed(struct vnode *n) {
    generation++;
    if (change_hook) change_hook(n);
}

const char *vfs_strerror(int err) {
    switch (err) {
    case VFS_OK:        return "tamam";
    case VFS_ENOENT:    return "böyle bir dosya ya da dizin yok";
    case VFS_EEXIST:    return "zaten var";
    case VFS_ENOTDIR:   return "dizin değil";
    case VFS_EISDIR:    return "bu bir dizin";
    case VFS_ENOTEMPTY: return "dizin boş değil (rm -r kullan)";
    case VFS_EINVAL:    return "geçersiz ad";
    case VFS_ENOMEM:    return "bellek yetersiz";
    case VFS_EBUSY:     return "kök ya da bulunduğun dizin silinemez";
    default:            return "bilinmeyen hata";
    }
}

static void stamp(struct vnode *n) { rtc_read(&n->mtime); }

void vfs_init(void) {
    root.name[0] = '\0';
    root.type = VFS_DIR;
    root.parent = &root;            // "/.." yine kök
    stamp(&root);
}

struct vnode *vfs_root(void) { return &root; }

// ---- yardımcılar -------------------------------------------------------------

static bool name_eq(const char *a, const char *b, size_t blen) {
    for (size_t i = 0; i < blen; i++) if (a[i] != b[i]) return false;
    return a[blen] == '\0';
}

static struct vnode *find_child(struct vnode *dir, const char *name, size_t len) {
    for (struct vnode *c = dir->first_child; c; c = c->next_sibling)
        if (name_eq(c->name, name, len)) return c;
    return NULL;
}

// Yolu bileşen bileşen yürür. Son bileşeni *last/*last_len'e bırakır (want_parent ise).
static int walk(struct vnode *cwd, const char *path, bool want_parent,
                struct vnode **out, const char **last, size_t *last_len) {
    if (!path || !*path) return VFS_EINVAL;
    struct vnode *cur = path[0] == '/' ? &root : (cwd ? cwd : &root);
    const char *p = path;

    for (;;) {
        while (*p == '/') p++;
        const char *start = p;
        while (*p && *p != '/') p++;
        size_t len = (size_t)(p - start);
        const char *rest = p;
        while (*rest == '/') rest++;
        bool is_last = *rest == '\0';

        if (len == 0) break; // yol "/" ile bitti
        if (is_last && want_parent) {
            if ((len == 1 && start[0] == '.') || (len == 2 && start[0] == '.' && start[1] == '.'))
                return VFS_EINVAL;
            if (len > VFS_NAME_MAX) return VFS_EINVAL;
            *last = start;
            *last_len = len;
            *out = cur;
            return VFS_OK;
        }
        if (cur->type != VFS_DIR) return VFS_ENOTDIR;
        if (len == 1 && start[0] == '.') { /* aynı dizin */ }
        else if (len == 2 && start[0] == '.' && start[1] == '.') cur = cur->parent;
        else {
            struct vnode *c = find_child(cur, start, len);
            if (!c) return VFS_ENOENT;
            cur = c;
        }
        if (is_last) break;
    }
    if (want_parent) return VFS_EINVAL; // "/" ya da "a/.." gibi: son bileşen yok
    *out = cur;
    return VFS_OK;
}

static struct vnode *new_node(struct vnode *parent, const char *name, size_t len, enum vnode_type type) {
    struct vnode *n = kzalloc(sizeof *n);
    if (!n) return NULL;
    for (size_t i = 0; i < len; i++) n->name[i] = name[i];
    n->name[len] = '\0';
    n->type = type;
    n->parent = parent;
    stamp(n);
    // Alfabetik sıralı ekle (ls düzgün görünsün)
    struct vnode **pp = &parent->first_child;
    while (*pp) {
        const char *a = (*pp)->name, *b = n->name;
        while (*a && *a == *b) { a++; b++; }
        if ((uint8_t)*a > (uint8_t)*b) break;
        pp = &(*pp)->next_sibling;
    }
    n->next_sibling = *pp;
    *pp = n;
    stamp(parent);
    changed(n);
    return n;
}

static void free_tree(struct vnode *n) {
    struct vnode *c = n->first_child;
    while (c) {
        struct vnode *nx = c->next_sibling;
        free_tree(c);
        c = nx;
    }
    kfree(n->data);
    kfree(n);
}

static bool is_ancestor_or_self(struct vnode *a, struct vnode *b) {
    for (struct vnode *x = b; ; x = x->parent) {
        if (x == a) return true;
        if (x == &root) return false;
    }
}

// ---- genel API ---------------------------------------------------------------

int vfs_resolve(struct vnode *cwd, const char *path, struct vnode **out) {
    rmutex_lock(&fs_mutex);
    int r = walk(cwd, path, false, out, NULL, NULL);
    rmutex_unlock(&fs_mutex);
    return r;
}

static int mkdir_locked(struct vnode *cwd, const char *path, bool parents, struct vnode **out) {
    if (parents) {
        // Her ara bileşeni sırayla oluştur
        char buf[VFS_PATH_MAX];
        size_t n = 0;
        const char *p = path;
        struct vnode *cur = NULL;
        if (*p == '/') buf[n++] = '/';
        for (;;) {
            while (*p == '/') p++;
            if (!*p) break;
            while (*p && *p != '/' && n < sizeof buf - 2) buf[n++] = *p++;
            buf[n] = '\0';
            int r = walk(cwd, buf, false, &cur, NULL, NULL);
            if (r == VFS_ENOENT) r = mkdir_locked(cwd, buf, false, &cur);
            if (r != VFS_OK) return r;
            if (cur->type != VFS_DIR) return VFS_ENOTDIR;
            buf[n++] = '/';
        }
        if (!cur) return VFS_EINVAL;
        if (out) *out = cur;
        return VFS_OK;
    }
    struct vnode *parent;
    const char *name;
    size_t len;
    int r = walk(cwd, path, true, &parent, &name, &len);
    if (r != VFS_OK) return r;
    if (parent->type != VFS_DIR) return VFS_ENOTDIR;
    if (find_child(parent, name, len)) return VFS_EEXIST;
    struct vnode *d = new_node(parent, name, len, VFS_DIR);
    if (!d) return VFS_ENOMEM;
    if (out) *out = d;
    return VFS_OK;
}

int vfs_mkdir(struct vnode *cwd, const char *path, bool parents, struct vnode **out) {
    rmutex_lock(&fs_mutex);
    int r = mkdir_locked(cwd, path, parents, out);
    rmutex_unlock(&fs_mutex);
    return r;
}

int vfs_create(struct vnode *cwd, const char *path, struct vnode **out) {
    rmutex_lock(&fs_mutex);
    struct vnode *parent, *f;
    const char *name;
    size_t len;
    int r = walk(cwd, path, true, &parent, &name, &len);
    if (r == VFS_OK && parent->type != VFS_DIR) r = VFS_ENOTDIR;
    if (r == VFS_OK) {
        f = find_child(parent, name, len);
        if (f && f->type == VFS_DIR) r = VFS_EISDIR;
        else if (!f && !(f = new_node(parent, name, len, VFS_FILE))) r = VFS_ENOMEM;
        if (r == VFS_OK && out) *out = f;
    }
    rmutex_unlock(&fs_mutex);
    return r;
}

int vfs_remove(struct vnode *cwd, const char *path, bool recursive, struct vnode *protect) {
    rmutex_lock(&fs_mutex);
    struct vnode *n;
    int r = walk(cwd, path, false, &n, NULL, NULL);
    if (r == VFS_OK) {
        if (n == &root || (protect && is_ancestor_or_self(n, protect))) r = VFS_EBUSY;
        else if (n->type == VFS_DIR && n->first_child && !recursive) r = VFS_ENOTEMPTY;
    }
    if (r == VFS_OK) {
        struct vnode **pp = &n->parent->first_child;
        while (*pp != n) pp = &(*pp)->next_sibling;
        *pp = n->next_sibling;
        struct vnode *par = n->parent;
        stamp(par);
        free_tree(n);
        changed(par);
    }
    rmutex_unlock(&fs_mutex);
    return r;
}

int vfs_write(struct vnode *f, const void *data, uint64_t len, bool append) {
    if (f->type != VFS_FILE) return VFS_EISDIR;
    rmutex_lock(&fs_mutex);
    uint64_t start = append ? f->size : 0;
    uint64_t need = start + len;
    int r = VFS_OK;
    if (need > f->capacity) {
        uint64_t cap = f->capacity ? f->capacity : 64;
        while (cap < need) cap *= 2;
        uint8_t *nd = krealloc(f->data, cap);
        if (!nd) r = VFS_ENOMEM;
        else { f->data = nd; f->capacity = cap; }
    }
    if (r == VFS_OK) {
        for (uint64_t i = 0; i < len; i++) f->data[start + i] = ((const uint8_t *)data)[i];
        f->size = need;
        stamp(f);
        changed(f);
    }
    rmutex_unlock(&fs_mutex);
    return r;
}

int64_t vfs_read(struct vnode *f, uint64_t offset, void *buf, uint64_t len) {
    if (f->type != VFS_FILE) return VFS_EISDIR;
    rmutex_lock(&fs_mutex);
    int64_t n = 0;
    if (offset < f->size) {
        n = (int64_t)(f->size - offset < len ? f->size - offset : len);
        for (int64_t i = 0; i < n; i++) ((uint8_t *)buf)[i] = f->data[offset + (uint64_t)i];
    }
    rmutex_unlock(&fs_mutex);
    return n;
}

void vfs_path(struct vnode *node, char *buf, size_t size) {
    rmutex_lock(&fs_mutex);
    // Kökten düğüme giden adları sondan başa yaz
    char tmp[VFS_PATH_MAX];
    size_t pos = sizeof tmp - 1;
    tmp[pos] = '\0';
    for (struct vnode *n = node; n != &root && pos > 1; n = n->parent) {
        size_t len = 0;
        while (n->name[len]) len++;
        if (len + 1 > pos) break;
        pos -= len;
        for (size_t i = 0; i < len; i++) tmp[pos + i] = n->name[i];
        tmp[--pos] = '/';
    }
    if (tmp[pos] == '\0') tmp[--pos] = '/';
    size_t i = 0;
    for (; tmp[pos + i] && i < size - 1; i++) buf[i] = tmp[pos + i];
    buf[i] = '\0';
    rmutex_unlock(&fs_mutex);
}

static void stats_walk(struct vnode *n, struct vfs_stats *s) {
    for (struct vnode *c = n->first_child; c; c = c->next_sibling) {
        if (c->type == VFS_DIR) { s->dirs++; stats_walk(c, s); }
        else { s->files++; s->bytes += c->size; }
    }
}

void vfs_stats(struct vfs_stats *out) {
    rmutex_lock(&fs_mutex);
    *out = (struct vfs_stats){ 0, 0, 0 };
    stats_walk(&root, out);
    rmutex_unlock(&fs_mutex);
}

// ---- initrd: ustar arşivi ----------------------------------------------------

static uint64_t octal(const char *s, int len) {
    uint64_t v = 0;
    for (int i = 0; i < len && s[i] >= '0' && s[i] <= '7'; i++) v = v * 8 + (uint64_t)(s[i] - '0');
    return v;
}

int vfs_load_tar(const void *data, uint64_t size) { return vfs_load_tar_prefix(data, size, NULL); }

int vfs_load_tar_prefix(const void *data, uint64_t size, const char *prefix) {
    const uint8_t *p = data, *end = p + size;
    int files = 0;
    while (p + 512 <= end) {
        const char *h = (const char *)p;
        if (h[0] == '\0') break;                         // arşiv sonu (boş blok)
        if (h[257] != 'u' || h[258] != 's' || h[259] != 't') return VFS_EINVAL; // "ustar"
        uint64_t fsize = octal(h + 124, 12);
        uint64_t mtime = octal(h + 136, 12);
        char type = h[156];

        // Tam ad: önek (155) + "/" + ad (100); baştaki "./" atılır
        char name[VFS_PATH_MAX];
        size_t n = 0;
        if (h[345]) {
            for (int i = 0; i < 155 && h[345 + i] && n < sizeof name - 2; i++) name[n++] = h[345 + i];
            name[n++] = '/';
        }
        for (int i = 0; i < 100 && h[i] && n < sizeof name - 1; i++) name[n++] = h[i];
        name[n] = '\0';
        const char *path = name;
        while (path[0] == '.' && path[1] == '/') path += 2;
        while (*path == '/') path++;

        const uint8_t *content = p + 512;
        if (content + fsize > end) return VFS_EINVAL;

        // macOS'un ekstra dosyalarını (._*) atla
        const char *base = path;
        for (const char *q = path; *q; q++) if (*q == '/' && q[1]) base = q + 1;
        bool skip = !*path || (base[0] == '.' && base[1] == '_');
        if (prefix) {
            for (const char *a = path, *b = prefix; *b; a++, b++)
                if (*a != *b) { skip = true; break; }
        }

        if (!skip && type == '5') {
            struct vnode *d;
            if (vfs_mkdir(&root, path, true, &d) == VFS_OK && mtime) rtc_from_unix(mtime, &d->mtime);
        } else if (!skip && (type == '0' || type == '\0')) {
            // Önce üst dizinleri oluştur
            char dir[VFS_PATH_MAX];
            size_t dl = (size_t)(base - path);
            for (size_t i = 0; i < dl; i++) dir[i] = path[i];
            dir[dl] = '\0';
            if (dl) vfs_mkdir(&root, dir, true, NULL);
            struct vnode *f;
            if (vfs_create(&root, path, &f) == VFS_OK && vfs_write(f, content, fsize, false) == VFS_OK) {
                if (mtime) rtc_from_unix(mtime, &f->mtime);
                files++;
            }
        }
        p = content + ((fsize + 511) & ~511ULL);
    }
    return files;
}

void vfs_clear(void) {
    rmutex_lock(&fs_mutex);
    struct vnode *c = root.first_child;
    while (c) {
        struct vnode *nx = c->next_sibling;
        free_tree(c);
        c = nx;
    }
    root.first_child = NULL;
    generation++;
    rmutex_unlock(&fs_mutex);
}

// ---- tar dışa aktarma ----------------------------------------------------------

// Diske yazılmayan dizinler: /tmp (geçici) ve /bin (her açılışta initrd'den gelir)
static bool is_tmp(struct vnode *n) {
    return n->parent == &root && n->type == VFS_DIR &&
           (name_eq(n->name, "tmp", 3) || name_eq(n->name, "bin", 3) || name_eq(n->name, "fat", 3));
}

static uint64_t export_size(struct vnode *d) {
    uint64_t total = 0;
    for (struct vnode *c = d->first_child; c; c = c->next_sibling) {
        if (is_tmp(c)) continue;
        total += 512;
        if (c->type == VFS_DIR) total += export_size(c);
        else total += (c->size + 511) & ~511ULL;
    }
    return total;
}

static void put_octal(char *field, int width, uint64_t v) {
    field[width - 1] = '\0';
    for (int i = width - 2; i >= 0; i--) { field[i] = (char)('0' + (v & 7)); v >>= 3; }
}

static void put_str(char *field, const char *s, int max) {
    for (int i = 0; i < max && s[i]; i++) field[i] = s[i];
}

// path: kökten itibaren "a/b/c" (baştaki / olmadan)
static uint8_t *export_walk(struct vnode *d, char *path, size_t plen, uint8_t *out) {
    for (struct vnode *c = d->first_child; c; c = c->next_sibling) {
        if (is_tmp(c)) continue;
        size_t len = plen, nl = 0;
        while (c->name[nl]) nl++;
        if (len + nl + 2 >= VFS_PATH_MAX) continue;    // çok uzun yol: atla
        for (size_t i = 0; i < nl; i++) path[len + i] = c->name[i];
        len += nl;
        if (c->type == VFS_DIR) path[len++] = '/';
        path[len] = '\0';

        char *h = (char *)out;
        for (int i = 0; i < 512; i++) h[i] = 0;
        // ad 100 karakterden uzunsa bir '/' noktasından önek (155) + ad (100) diye böl
        if (len <= 100) {
            put_str(h, path, 100);
        } else {
            size_t split = len - 1;
            while (split > 0 && (path[split] != '/' || len - split - 1 > 100)) split--;
            if (split == 0 || split > 155) continue;
            put_str(h + 345, path, (int)split);
            put_str(h, path + split + 1, 100);
        }
        put_octal(h + 100, 8, c->type == VFS_DIR ? 0755 : 0644);
        put_octal(h + 108, 8, 0);
        put_octal(h + 116, 8, 0);
        put_octal(h + 124, 12, c->type == VFS_DIR ? 0 : c->size);
        put_octal(h + 136, 12, rtc_to_unix(&c->mtime));
        h[156] = c->type == VFS_DIR ? '5' : '0';
        put_str(h + 257, "ustar", 6);
        h[263] = '0'; h[264] = '0';
        put_str(h + 265, "anka", 32);
        put_str(h + 297, "anka", 32);
        for (int i = 148; i < 156; i++) h[i] = ' ';     // sağlama toplamı: alan boşlukmuş gibi topla
        uint32_t sum = 0;
        for (int i = 0; i < 512; i++) sum += (uint8_t)h[i];
        put_octal(h + 148, 7, sum);
        h[155] = ' ';
        out += 512;

        if (c->type == VFS_DIR) {
            out = export_walk(c, path, len, out);
        } else {
            for (uint64_t i = 0; i < c->size; i++) out[i] = c->data[i];
            uint64_t padded = (c->size + 511) & ~511ULL;
            for (uint64_t i = c->size; i < padded; i++) out[i] = 0;
            out += padded;
        }
    }
    return out;
}

int vfs_export_tar(uint8_t **out, uint64_t *size) {
    rmutex_lock(&fs_mutex);
    uint64_t total = export_size(&root) + 1024;   // sonda iki boş blok
    uint8_t *buf = kmalloc(total);
    if (!buf) { rmutex_unlock(&fs_mutex); return VFS_ENOMEM; }
    char path[VFS_PATH_MAX];
    path[0] = '\0';
    uint8_t *end = export_walk(&root, path, 0, buf);
    for (int i = 0; i < 1024; i++) end[i] = 0;
    *out = buf;
    *size = (uint64_t)(end - buf) + 1024;
    rmutex_unlock(&fs_mutex);
    return VFS_OK;
}

bool vfs_is_within(struct vnode *node, struct vnode *dir) {
    rmutex_lock(&fs_mutex);
    bool r = node && dir && is_ancestor_or_self(dir, node);
    rmutex_unlock(&fs_mutex);
    return r;
}
