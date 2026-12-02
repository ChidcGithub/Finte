/* Cooperative x86_64 context switch.
 *
 * kx_switch(&from->sp, to->sp) saves RFLAGS and the callee-saved register
 * set, then returns on the other stack. Saving RFLAGS lets a flow run with
 * interrupts enabled while the scheduler runs with them disabled. New stacks
 * are prepared by hal_ctx_create with a flags slot, six dummy callee-saved
 * slots, and kx_trampoline.
 */
.text
.code64
.globl kx_switch
.type kx_switch, @function
kx_switch:
    /* SSE2 state is user-visible on x86_64; keep 16 XMM registers per flow. */
    sub $256, %rsp
    movdqu %xmm0, 0(%rsp)
    movdqu %xmm1, 16(%rsp)
    movdqu %xmm2, 32(%rsp)
    movdqu %xmm3, 48(%rsp)
    movdqu %xmm4, 64(%rsp)
    movdqu %xmm5, 80(%rsp)
    movdqu %xmm6, 96(%rsp)
    movdqu %xmm7, 112(%rsp)
    movdqu %xmm8, 128(%rsp)
    movdqu %xmm9, 144(%rsp)
    movdqu %xmm10, 160(%rsp)
    movdqu %xmm11, 176(%rsp)
    movdqu %xmm12, 192(%rsp)
    movdqu %xmm13, 208(%rsp)
    movdqu %xmm14, 224(%rsp)
    movdqu %xmm15, 240(%rsp)
    push %rbp
    push %rbx
    push %r12
    push %r13
    push %r14
    push %r15
    pushfq
    mov %rsp, (%rdi)
    mov %rsi, %rsp
    popfq
    pop %r15
    pop %r14
    pop %r13
    pop %r12
    pop %rbx
    pop %rbp
    movdqu 0(%rsp), %xmm0
    movdqu 16(%rsp), %xmm1
    movdqu 32(%rsp), %xmm2
    movdqu 48(%rsp), %xmm3
    movdqu 64(%rsp), %xmm4
    movdqu 80(%rsp), %xmm5
    movdqu 96(%rsp), %xmm6
    movdqu 112(%rsp), %xmm7
    movdqu 128(%rsp), %xmm8
    movdqu 144(%rsp), %xmm9
    movdqu 160(%rsp), %xmm10
    movdqu 176(%rsp), %xmm11
    movdqu 192(%rsp), %xmm12
    movdqu 208(%rsp), %xmm13
    movdqu 224(%rsp), %xmm14
    movdqu 240(%rsp), %xmm15
    add $256, %rsp
    ret
.size kx_switch, . - kx_switch

.globl kx_trampoline
.type kx_trampoline, @function
kx_trampoline:
    and $-16, %rsp
    call finte_hal_bootstrap
    ud2
.size kx_trampoline, . - kx_trampoline

.section .note.GNU-stack, "", @progbits
