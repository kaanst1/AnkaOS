#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "rtc.h"

#define VFS_NAME_MAX 63
#define VFS_PATH_MAX 256

enum vnode_type { VFS_FILE, VFS_DIR };

// RAM dosya sistemi düğümü (dosya ya da dizin)
struct vnode {
    char name[VFS_NAME_MAX + 1];
    enum vnode_type type;
    struct vnode *parent;
    struct vnode *first_child, *next_sibling;   // dizinler için
    uint8_t *data;                               // dosyalar için (heap)
    uint64_t size, capacity;
    struct rtc_time mtime;
};

// Hata kodları (negatif)
#define VFS_OK        0
#define VFS_ENOENT   -1   // yok
#define VFS_EEXIST   -2   // zaten var
#define VFS_ENOTDIR  -3   // dizin değil
#define VFS_EISDIR   -4   // bir dizin
#define VFS_ENOTEMPTY -5  // dizin boş değil
#define VFS_EINVAL   -6   // geçersiz yol/ad
#define VFS_ENOMEM   -7   // bellek yok
#define VFS_EBUSY    -8   // kök ya da çalışma dizini silinemez

const char *vfs_strerror(int err);

void vfs_init(void);
struct vnode *vfs_root(void);

// Yollar mutlak ("/a/b") ya da cwd'ye göreli ("a/../b") olabilir.
int vfs_resolve(struct vnode *cwd, const char *path, struct vnode **out);
int vfs_mkdir(struct vnode *cwd, const char *path, bool parents, struct vnode **out);
int vfs_create(struct vnode *cwd, const char *path, struct vnode **out); // varsa mevcut dosyayı döner
int vfs_remove(struct vnode *cwd, const char *path, bool recursive, struct vnode *protect);
int vfs_write(struct vnode *file, const void *data, uint64_t len, bool append);
int64_t vfs_read(struct vnode *file, uint64_t offset, void *buf, uint64_t len);
void vfs_path(struct vnode *node, char *buf, size_t size);

struct vfs_stats { uint64_t files, dirs, bytes; };
void vfs_stats(struct vfs_stats *out);

// ustar arşivini köke açar; yüklenen dosya sayısını döner (hata: negatif)
int vfs_load_tar(const void *data, uint64_t size);
// Sadece yolu prefix ile başlayan girdileri yükler (ör. "bin/"); varolan dosyaların üstüne yazar
int vfs_load_tar_prefix(const void *data, uint64_t size, const char *prefix);

// Her değişiklikte artan sayaç (kalıcılık katmanı "kaydedilmemiş değişiklik var mı" diye bakar)
uint64_t vfs_generation(void);
// Kök hariç her şeyi siler
void vfs_clear(void);
// Tüm ağacı ustar arşivi olarak dışa aktarır (/tmp, /bin ve /fat hariç). *out heap'ten; kfree ile bırak.
int vfs_export_tar(uint8_t **out, uint64_t *size);

// node, dir'in kendisi ya da altında mı?
bool vfs_is_within(struct vnode *node, struct vnode *dir);

// Her değişiklikte değişen düğümle çağrılır (FAT32 'kirli' takibi için)
void vfs_set_change_hook(void (*hook)(struct vnode *n));
