/*
 * Görev değiştirme (context switch).
 *
 * void context_switch(uint64_t *old_rsp, uint64_t new_rsp)
 *   System V ABI'ye göre çağrılan fonksiyonun koruması gereken register'lar
 *   (rbx, rbp, r12-r15) mevcut stack'e itilir, stack işaretçisi *old_rsp'ye kaydedilir,
 *   yeni görevin stack'ine geçilip onun register'ları geri alınır. "ret" yeni görevin
 *   context_switch'i çağırdığı yere (ya da yeni görevse task_trampoline'a) döner.
 *   Diğer register'ları zaten çağıran taraf (C derleyicisi / kesme girişi) saklamıştır.
 */
.section .text

.global context_switch
context_switch:
    pushq %rbx
    pushq %rbp
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsp, (%rdi)
    movq %rsi, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbp
    popq %rbx
    ret

/*
 * Yeni bir görevin ilk çalıştığı yer. task_create stack'i öyle hazırlar ki
 * context_switch'in "ret"i buraya gelir; r12 = giriş fonksiyonu, r13 = argümanı.
 * Zamanlayıcı kesmeler kapalıyken geçiş yapar, bu yüzden önce kesmeleri açarız.
 */
.global task_trampoline
task_trampoline:
    call sched_after_switch /* bırakılan görevi "çalışmıyor" işaretle (çekirdek kilidi tutuluyor) */
    sti
    movq %r13, %rdi
    callq *%r12
    call task_exit          /* görev fonksiyonu dönerse görevi bitir (geri dönmez) */
    ud2

/*
 * void enter_user(uint64_t rip, uint64_t rsp, uint64_t argc, uint64_t argv)
 *   Ring 3'e ilk geçiş: iretq'nun beklediği çerçeveyi (SS, RSP, RFLAGS, CS, RIP) kurup atlar.
 *   Program _start'ta rdi = argc, rsi = argv bulur. Diğer register'lar sıfırlanır ki kernel'den
 *   programa bilgi sızmasın.
 */
.global enter_user
enter_user:
    pushq $0x1B             /* SS: kullanıcı veri segmenti | RPL 3 */
    pushq %rsi              /* RSP */
    pushq $0x202            /* RFLAGS: kesmeler açık */
    pushq $0x23             /* CS: kullanıcı kod segmenti | RPL 3 */
    pushq %rdi              /* RIP */
    movq %rdx, %rdi         /* argc */
    movq %rcx, %rsi         /* argv */
    xorl %eax, %eax
    xorl %ebx, %ebx
    xorl %ecx, %ecx
    xorl %edx, %edx
    xorl %ebp, %ebp
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    xorl %r10d, %r10d
    xorl %r11d, %r11d
    xorl %r12d, %r12d
    xorl %r13d, %r13d
    xorl %r14d, %r14d
    xorl %r15d, %r15d
    iretq

.section .note.GNU-stack, "", @progbits
