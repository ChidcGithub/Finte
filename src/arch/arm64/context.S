/* arm64 cooperative context switch.
 *
 * arm64_switch(&from->sp, to->sp) saves x19-x30 and DAIF, then returns on the
 * other stack. New frames are prepared by hal_ctx_create with x30 pointing at
 * arm64_trampoline. */
.text
.globl arm64_switch
.type arm64_switch, %function
arm64_switch:
    stp x19, x20, [sp, #-112]!
    stp x21, x22, [sp, #16]
    stp x23, x24, [sp, #32]
    stp x25, x26, [sp, #48]
    stp x27, x28, [sp, #64]
    stp x29, x30, [sp, #80]
    mrs x9, daif
    str x9, [sp, #96]
    mrs x9, sp_el0
    str x9, [sp, #104]
    mov x9, sp
    str x9, [x0]
    mov sp, x1
    ldr x9, [sp, #96]
    msr daif, x9
    ldr x9, [sp, #104]
    msr sp_el0, x9
    ldp x29, x30, [sp, #80]
    ldp x27, x28, [sp, #64]
    ldp x25, x26, [sp, #48]
    ldp x23, x24, [sp, #32]
    ldp x21, x22, [sp, #16]
    ldp x19, x20, [sp], #112
    ret
.size arm64_switch, . - arm64_switch

/* Save/restore the full EL1/EL0 FP/SIMD register file (q0-q31, FPCR, FPSR)
 * into a 16-byte aligned 528-byte fhal_ctx_t state slot.  The kernel itself
 * is built with -mgeneral-regs-only, but user programs and the Fresco
 * renderer execute floating-point code, so every Thread context must carry
 * its own FP/SIMD state across preemption and cooperative switches. */
.globl arm64_fpsimd_save
.type arm64_fpsimd_save, %function
arm64_fpsimd_save:
    stp q0, q1, [x0, #0]
    stp q2, q3, [x0, #32]
    stp q4, q5, [x0, #64]
    stp q6, q7, [x0, #96]
    stp q8, q9, [x0, #128]
    stp q10, q11, [x0, #160]
    stp q12, q13, [x0, #192]
    stp q14, q15, [x0, #224]
    stp q16, q17, [x0, #256]
    stp q18, q19, [x0, #288]
    stp q20, q21, [x0, #320]
    stp q22, q23, [x0, #352]
    stp q24, q25, [x0, #384]
    stp q26, q27, [x0, #416]
    stp q28, q29, [x0, #448]
    stp q30, q31, [x0, #480]
    mrs x9, fpcr
    mrs x10, fpsr
    str x9, [x0, #512]
    str x10, [x0, #520]
    ret
.size arm64_fpsimd_save, . - arm64_fpsimd_save

.globl arm64_fpsimd_restore
.type arm64_fpsimd_restore, %function
arm64_fpsimd_restore:
    ldr x9, [x0, #512]
    ldr x10, [x0, #520]
    msr fpcr, x9
    msr fpsr, x10
    ldp q0, q1, [x0, #0]
    ldp q2, q3, [x0, #32]
    ldp q4, q5, [x0, #64]
    ldp q6, q7, [x0, #96]
    ldp q8, q9, [x0, #128]
    ldp q10, q11, [x0, #160]
    ldp q12, q13, [x0, #192]
    ldp q14, q15, [x0, #224]
    ldp q16, q17, [x0, #256]
    ldp q18, q19, [x0, #288]
    ldp q20, q21, [x0, #320]
    ldp q22, q23, [x0, #352]
    ldp q24, q25, [x0, #384]
    ldp q26, q27, [x0, #416]
    ldp q28, q29, [x0, #448]
    ldp q30, q31, [x0, #480]
    ret
.size arm64_fpsimd_restore, . - arm64_fpsimd_restore

.globl arm64_trampoline
.type arm64_trampoline, %function
arm64_trampoline:
    mov x9, sp
    and x9, x9, #0xfffffffffffffff0
    mov sp, x9
    bl finte_hal_bootstrap
    brk #0
.size arm64_trampoline, . - arm64_trampoline
