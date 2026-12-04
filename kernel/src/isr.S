/*
 * Kesme giriş noktaları (Interrupt Service Routine stub'ları).
 *
 * Bazı exception'larda CPU stack'e bir "hata kodu" koyar, bazılarında koymaz.
 * Stack düzeni her durumda aynı olsun diye kodsuzlara sahte 0 push ediyoruz,
 * sonra vektör numarasını push edip ortak işleyiciye atlıyoruz.
 */

.section .text

.macro ISR_NOERR n
isr\n:
    pushq $0
    pushq $\n
    jmp isr_common
.endm

.macro ISR_ERR n
isr\n:
    pushq $\n
    jmp isr_common
.endm

/* CPU'nun hata kodu push ettiği exception'lar */
.irp n, 8,10,11,12,13,14,17,21,29,30
    ISR_ERR \n
.endr

/* Geri kalanı: diğer exception'lar + ileride donanım kesmeleri (IRQ 0-15 -> 32-47) */
.irp n, 0,1,2,3,4,5,6,7,9,15,16,18,19,20,22,23,24,25,26,27,28,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,128,240,255
    ISR_NOERR \n
.endr

.global isr240   /* SMP: işlemciler arası kesme (IPI) */

.global isr255   /* APIC sahte kesme vektörü */
.global isr128   /* sistem çağrısı: int 0x80 */

isr_common:
    cld
    pushq %rax
    pushq %rbx
    pushq %rcx
    pushq %rdx
    pushq %rsi
    pushq %rdi
    pushq %rbp
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    movq %rsp, %rdi          /* 1. argüman: struct interrupt_frame * */
    call isr_handler

    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rbp
    popq %rdi
    popq %rsi
    popq %rdx
    popq %rcx
    popq %rbx
    popq %rax

    addq $16, %rsp           /* vektör + hata kodu */
    iretq

/* idt.c'nin kullandığı adres tablosu: isr_stub_table[i] = isr<i> */
.section .rodata
.global isr_stub_table
isr_stub_table:
.irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47
    .quad isr\n
.endr

.section .note.GNU-stack, "", @progbits
