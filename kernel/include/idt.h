#pragma once
#include <stdint.h>

// isr.S'nin stack'e bıraktığı düzen (düşük adresten yükseğe).
struct interrupt_frame {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t vector, error_code;
    // CPU'nun otomatik push ettikleri:
    uint64_t rip, cs, rflags, rsp, ss;
};

void idt_init(void);
void idt_load(void);   // IDT'yi bu işlemciye yükle (AP'ler için de)
