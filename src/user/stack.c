/* Touch a stack frame larger than the initial four pages. The kernel grows
 * the stack on the fault; a hard limit is the guard region. */
#include "syscall.h"

#define SYS_WRITE_FD 14
#define SYS_EXIT 60
#define STACK_BYTES (48 * 1024)

void _start(void)
{
    volatile unsigned char buf[STACK_BYTES];
    unsigned long sum = 0;
    for (unsigned long i = 0; i < STACK_BYTES; i++) {
        buf[i] = (unsigned char)(i * 7 + 3);
        sum += buf[i];
    }
    int ok = sum != 0 && buf[0] == 3 && buf[STACK_BYTES - 1] ==
             (unsigned char)((STACK_BYTES - 1) * 7 + 3);
    const char *msg = ok ? "stack grow: OK\n" : "stack grow: FAIL\n";
    unsigned long n = 0;
    while (msg[n]) {
        n++;
    }
    fuser_syscall(SYS_WRITE_FD, 1, (long)msg, (long)n);
    fuser_syscall(SYS_EXIT, ok ? 0 : 1, 0, 0);
    for (;;) {
    }
}
