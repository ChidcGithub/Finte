/* User-mode entry, GDT reload and int 0x80 syscall gate. */
.text
.code64

.globl um_load_gdt
.type um_load_gdt, @function
um_load_gdt:
    lgdt (%rdi)
    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %ss
    pushq $0x08
    leaq 1f(%rip), %rax
    pushq %rax
    lretq
1:
    ret
.size um_load_gdt, . - um_load_gdt

.globl um_enter
.type um_enter, @function
um_enter:
    /* rdi = user RIP, rsi = user stack top, rdx = RFLAGS */
    pushq $0x1B              /* user SS */
    pushq %rsi               /* user RSP */
    pushq %rdx               /* RFLAGS */
    pushq $0x23              /* user CS */
    pushq %rdi               /* user RIP */
    iretq
.size um_enter, . - um_enter

.globl um_enter_arg
.type um_enter_arg, @function
um_enter_arg:
    /* rdi = user RIP, rsi = arg (user RDI), rdx = user RSP, rcx = RFLAGS */
    pushq $0x1B              /* user SS */
    pushq %rdx               /* user RSP */
    pushq %rcx               /* RFLAGS */
    pushq $0x23              /* user CS */
    pushq %rdi               /* user RIP */
    movq %rsi, %rdi          /* first argument register for the entry */
    xorl %eax, %eax
    xorl %ebx, %ebx
    xorl %ecx, %ecx
    xorl %edx, %edx
    xorl %esi, %esi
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
.size um_enter_arg, . - um_enter_arg

.globl um_enter_compat
.type um_enter_compat, @function
um_enter_compat:
    /* rdi = user EIP, rsi = user ESP, rdx = RFLAGS */
    pushq $0x1B              /* user data selector */
    pushq %rsi               /* user ESP, zero extended */
    pushq %rdx               /* RFLAGS */
    pushq $0x3B              /* 32-bit user CS descriptor */
    pushq %rdi               /* user EIP */
    iretq
.size um_enter_compat, . - um_enter_compat

.globl isr128
.type isr128, @function
isr128:
    push %rax
    push %rbx
    push %rcx
    push %rdx
    push %rsi
    push %rdi
    push %rbp
    push %r8
    push %r9
    push %r10
    push %r11
    push %r12
    push %r13
    push %r14
    push %r15
    mov %rsp, %rdi
    call usermode_syscall
    jmp um_restore
.size isr128, . - isr128

/* Linux x86_64 syscall instruction entry. GS still addresses the kernel's
 * per-CPU block, so %gs:8 is the guarded kernel stack supplied by
 * hal_user_bind_stack and %gs:16 is the scratch user-RSP slot. */
.globl um_syscall_entry
.type um_syscall_entry, @function
um_syscall_entry:
    movq %rsp, %gs:16
    movq %gs:8, %rsp
    pushq %gs:16             /* frame[17] user RSP */
    pushq %r11               /* frame[16] user RFLAGS */
    pushq %rcx               /* frame[15] user RIP */
    pushq %rax               /* frame[14] syscall number/return */
    pushq %rbx               /* frame[13] */
    pushq %rcx               /* frame[12] */
    pushq %rdx               /* frame[11] */
    pushq %rsi               /* frame[10] */
    pushq %rdi               /* frame[9] */
    pushq %rbp               /* frame[8] */
    pushq %r8                /* frame[7] */
    pushq %r9                /* frame[6] */
    pushq %r10               /* frame[5] */
    pushq %r11               /* frame[4] */
    pushq %r12               /* frame[3] */
    pushq %r13               /* frame[2] */
    pushq %r14               /* frame[1] */
    pushq %r15               /* frame[0] */
    movq %rsp, %rdi
    call usermode_linux_syscall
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
    popq %rcx                /* user RIP */
    popq %r11                /* user RFLAGS */
    popq %rsp                /* user RSP */
    sysretq
.size um_syscall_entry, . - um_syscall_entry

.globl um_restore
.type um_restore, @function
um_restore:
    pop %r15
    pop %r14
    pop %r13
    pop %r12
    pop %r11
    pop %r10
    pop %r9
    pop %r8
    pop %rbp
    pop %rdi
    pop %rsi
    pop %rdx
    pop %rcx
    pop %rbx
    pop %rax
    iretq
.size um_restore, . - um_restore

.globl um_enter_frame
.type um_enter_frame, @function
um_enter_frame:
    /* rdi = saved 160-byte frame, rsi = kernel stack top */
    sub $160, %rsi
    mov %rdi, %r8
    mov %rsi, %r9
    mov %r9, %rdi
    mov %r8, %rsi
    mov $20, %rcx
    rep movsq
    mov %r9, %rsp
    jmp um_restore
.size um_enter_frame, . - um_enter_frame

.section .note.GNU-stack, "", @progbits
