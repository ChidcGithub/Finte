/* Busy-loop probe: runs long enough to take timer interrupts in 32-bit
 * compatibility mode, then exits through int 0x80. */
.code32
.section .text
.globl _start
_start:
    movl $20000000, %ecx
1:
    decl %ecx
    jnz 1b
    movl $4, %eax
    movl $1, %ebx
    movl $msg, %ecx
    movl $msglen, %edx
    int $0x80
    movl $1, %eax
    xorl %ebx, %ebx
    int $0x80
msg:
    .ascii "a.out spin complete\n"
    .set msglen, . - msg
