#pragma once
#include <stdbool.h>
#include "idt.h"

// Sistem çağrısı numaraları (kullanıcı tarafı: user/include/anka.h ile aynı olmalı)
// Çağrı: int 0x80; rax = numara, rdi/rsi/rdx/r10 = argümanlar, sonuç rax'ta
#define SYS_EXIT        0   // (kod)
#define SYS_WRITE       1   // (metin, uzunluk) -> yazılan
#define SYS_READ_KEY    2   // () -> Unicode tuş (bekler)
#define SYS_SLEEP       3   // (ms)
#define SYS_UPTIME      4   // () -> ms
#define SYS_GETPID      5   // () -> görev id
#define SYS_FILE_READ   6   // (yol, tampon, en fazla) -> okunan bayt ya da negatif hata
#define SYS_FILE_WRITE  7   // (yol, veri, uzunluk, ekle?) -> 0 ya da negatif hata
#define SYS_SYSINFO     8   // (struct anka_sysinfo *)
#define SYS_SET_COLOR   9   // (0xRRGGBB)
#define SYS_TIME        10  // (struct anka_time *)
#define SYS_KEY_READY   11  // () -> 1 tuş bekliyor, 0 yok
#define SYS_SBRK        12  // (artış) -> eski heap sonu ya da negatif hata
#define SYS_SPAWN       13  // (yol, argv[], argc, stdin+1, stdout+1) -> pid; 0 = ekran/klavye
#define SYS_WAIT        14  // (pid, bekle?) -> çıkış kodu; -11 hâlâ çalışıyor; -10 böyle çocuk yok
#define SYS_KILL        15  // (pid) -> 0 / -1
#define SYS_CHDIR       16  // (yol)
#define SYS_GETCWD      17  // (tampon, boyut)
#define SYS_READDIR     18  // (yol, struct anka_dirent[], en fazla) -> girdi sayısı
#define SYS_STAT        19  // (yol, struct anka_stat *)
#define SYS_MKDIR       20  // (yol, üst dizinler de?)
#define SYS_UNLINK      21  // (yol, özyinelemeli?)
#define SYS_PS          22  // (struct anka_task[], en fazla) -> görev sayısı
#define SYS_KCMD        23  // (argv[], argc) -> 0; -100 böyle çekirdek komutu yok
#define SYS_KCMD_LIST   24  // (tampon, boyut): "ad\taçıklama\n" satırları

#define SYS_LOOKUP      25  // (alan_adı, ip4_t *) -> 0 / -1
#define SYS_CONNECT     26  // (ip, port, zaman_aşımı_ms) -> handle
#define SYS_SEND        27  // (handle, veri, uzunluk) -> uzunluk / -1
#define SYS_RECV        28  // (handle, tampon, en fazla, zaman_aşımı_ms) -> bayt; 0 kapandı; -1 hata; -2 zaman aşımı
#define SYS_CLOSE       29  // (handle)
#define SYS_PIPE        30  // (int uç[2]) -> 0; uç[0] okuma, uç[1] yazma
#define SYS_READ        31  // (handle ya da -1=stdin, tampon, en fazla, bekleme_yok?) -> bayt; 0 EOF; -11 veri yok
#define SYS_SET_STDOUT  32  // (handle ya da -1=ekran) kendi çıktısını yönlendir
#define SYS_CTRL_C      33  // () -> Ctrl+C basıldıysa 1 (bayrağı temizler)
#define SYS_NETINFO     34  // (struct anka_netinfo *)
#define SYS_RANDOM      35  // (tampon, uzunluk) -> 1: donanım (RDRAND), 0: yedek kaynak
#define SYS_WIN_CREATE  36  // (genişlik, yükseklik, başlık) -> handle
#define SYS_WIN_DRAW    37  // (handle, pikseller 0xRRGGBB, genişlik, yükseklik)
#define SYS_WIN_EVENT   38  // (handle, struct uwin_event *, bekleme_ms) -> 1 olay / 0 yok
#define SYS_STDOUT_TTY  39  // () -> 1: çıktı ekrana gidiyor, 0: pipe/dosyaya yönlendirilmiş
struct interrupt_frame;
bool syscall_lockfree(struct interrupt_frame *f);   // kilitsiz yol (bkz. syscall.c)
#define SYS_GETENV      43  // (ad, tampon, boyut) değer uzunluğu ya da -1 (yok); ad boş/NULL: tüm blok
#define SYS_SETENV      44  // (ad, değer) değer NULL: sil. Çocuk süreçler başlarken kopyalar
#define SYS_STDIN_TTY   45  // () -> 1: giriş klavyeden, 0: pipe
#define SYS_SET_STDIN   46  // (okuma ucu handle ya da -1=klavye) kendi girişini yönlendir; önceki değeri döner
#define SYS_CHILD_WAIT  47
#define SYS_CLIP_SET    48  // (tampon, uzunluk) sistem panosuna yaz (UTF-8, en çok 1 MiB)
#define SYS_CLIP_GET    49  // (tampon, en çok) panoyu oku; panodaki tam uzunluğu döner  // (ms) en fazla ms uyu; bir çocuk bitince hemen dön (1: bitmiş çocuk var)
#define SYS_SET_STDERR  42  // (handle, -1=ekran, -2=stdout'u izle) kendi standart hatasını yönlendir; çocuklar devralır; önceki değeri döner
#define SYS_SETTING     41  // (işlem, a, b, c): 0 oku(ad, tampon, boyut), 1 yaz(ad, değer), 2 bilgi(i, struct anka_setting *)
#define SYS_SOUND       40  // (işlem, a, b, c, d): 0 ton, 1 PCM, 2 sustur, 3 kalan PCM ms, 4 ses var mı

#define SYSCALL_VECTOR 0x80

void syscall_dispatch(struct interrupt_frame *f);

struct anka_setting {
    char key[16];
    char value[24];
    char desc[64];
    char choices[40];
};
