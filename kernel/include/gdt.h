#pragma once

// Segment seçicileri (GDT'deki index * 8, kullanıcı segmentlerinde | 3 = RPL 3)
#define GDT_KERNEL_CODE 0x08
#define GDT_KERNEL_DATA 0x10
#define GDT_USER_DATA   0x18
#define GDT_USER_CODE   0x20
#define GDT_USER_CS     (GDT_USER_CODE | 3)   // RPL 3
#define GDT_USER_SS     (GDT_USER_DATA | 3)
#define GDT_TSS         0x28

// Double fault, bozuk bir stack yüzünden de olabileceğinden ayrı bir stack'te (IST1) çalışır.
#define IST_DOUBLE_FAULT 1

void gdt_init(void);

#include <stdint.h>
void gdt_set_kernel_stack(uint64_t top);
void gdt_init_cpu(int cpu);   // işlemciye kendi GDT/TSS'ini kurup yükler (AP'ler)
int gdt_cpu_index(void);      // bu kodu çalıştıran işlemcinin numarası (0 = BSP)
