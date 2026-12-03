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
    sti
    movq %r13, %rdi
    callq *%r12
    call task_exit          /* görev fonksiyonu dönerse görevi bitir (geri dönmez) */
    ud2

.section .note.GNU-stack, "", @progbits
