/* Print the address of one anonymous mapping so two runs can be compared. */
#include "syscall.h"

#define SYS_MMAP 7
#define SYS_MUNMAP 8
#define SYS_WRITE_FD 14
#define SYS_EXIT 60

static void print_hex(unsigned long v)
{
    static const char digits[] = "0123456789abcdef";
    char out[19];
    out[0] = '0';
    out[1] = 'x';
    for (int i = 0; i < 16; i++) {
        out[2 + i] = digits[(v >> ((15 - i) * 4)) & 0xF];
    }
    out[18] = '\n';
    fuser_syscall(SYS_WRITE_FD, 1, (long)out, (long)sizeof(out));
}

void _start(void)
{
    long va = fuser_syscall(SYS_MMAP, 0, 4096, 3);
    const char *prefix = "aslr: ";
    fuser_syscall(SYS_WRITE_FD, 1, (long)prefix, 6);
    if (va <= 0) {
        const char *bad = "failed\n";
        fuser_syscall(SYS_WRITE_FD, 1, (long)bad, 7);
        fuser_syscall(SYS_EXIT, 1, 0, 0);
        for (;;) {
        }
    }
    print_hex((unsigned long)va);
    fuser_syscall(SYS_MUNMAP, va, 4096, 0);
    fuser_syscall(SYS_EXIT, 0, 0, 0);
    for (;;) {
    }
}
