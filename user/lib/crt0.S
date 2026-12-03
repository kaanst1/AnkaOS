/* Programın giriş noktası: kernel rdi = argc, rsi = argv ile buraya atlar. */
.section .text
.global _start
_start:
    xorl %ebp, %ebp         /* yığın izi burada bitsin */
    andq $-16, %rsp         /* ABI: çağrıdan önce 16 bayt hizalı */
    call main
    movl %eax, %edi         /* main'in dönüş değeri = çıkış kodu */
    call exit
    ud2

.section .note.GNU-stack, "", @progbits
