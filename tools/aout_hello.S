/* Minimal Linux 1.0 i386 a.out probe: write(1, "hello...", len); exit(0).
 * Built as QMAGIC with text mapped at 0x1000 and the 32-byte header at
 * file offset 0 (see tools/mkaout.py). */
.code32
.section .text
.globl _start
_start:
    movl $4, %eax
    movl $1, %ebx
    movl $msg, %ecx
    movl $msglen, %edx
    int $0x80
    movl $1, %eax
    xorl %ebx, %ebx
    int $0x80
msg:
    .ascii "hello from a.out i386\n"
    .set msglen, . - msg
