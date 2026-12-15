/* uselib() alignment probe: load /lib/thinlib (ZMAGIC with a_text=0x123)
 * and check that its data segment was mapped at the 1024-byte-aligned
 * virtual address 0x63000400 rather than immediately after text. */
.code32
.section .text
.globl _start
_start:
    movl $86, %eax
    movl $libpath, %ebx
    int $0x80
    testl %eax, %eax
    jne fail
    movl 0x63000400, %eax
    cmpl $0x11223344, %eax
    jne fail
    movl $4, %eax
    movl $1, %ebx
    movl $okmsg, %ecx
    movl $oklen, %edx
    int $0x80
    movl $1, %eax
    xorl %ebx, %ebx
    int $0x80
fail:
    movl $4, %eax
    movl $1, %ebx
    movl $failmsg, %ecx
    movl $faillen, %edx
    int $0x80
    movl $1, %eax
    movl $1, %ebx
    int $0x80
libpath:
    .asciz "/lib/thinlib"
okmsg:
    .ascii "uselib ZMAGIC align OK\n"
    .set oklen, . - okmsg
failmsg:
    .ascii "uselib ZMAGIC align FAIL\n"
    .set faillen, . - failmsg
