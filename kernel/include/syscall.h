#pragma once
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

#define SYSCALL_VECTOR 0x80

void syscall_dispatch(struct interrupt_frame *f);
