#ifndef FINTE_USER_SYSCALL_H
#define FINTE_USER_SYSCALL_H

/* Native user syscall ABI: x86_64 uses int 0x80 with rax/rdi/rsi/rdx;
 * AArch64 uses svc #0 with x8 = number and x0-x2 = arguments. */
static inline long fuser_syscall6(long nr, long a, long b, long c,
                                  long d, long e, long f)
{
#if defined(__aarch64__)
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    register long x3 __asm__("x3") = d;
    register long x4 __asm__("x4") = e;
    register long x5 __asm__("x5") = f;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
                     : "memory");
    return x0;
#else
    register long rax __asm__("rax") = nr;
    register long rdi __asm__("rdi") = a;
    register long rsi __asm__("rsi") = b;
    register long rdx __asm__("rdx") = c;
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    register long r9 __asm__("r9") = f;
    __asm__ volatile("int $0x80"
                     : "+r"(rax)
                     : "r"(rdi), "r"(rsi), "r"(rdx), "r"(r10), "r"(r8),
                       "r"(r9)
                     : "memory");
    return rax;
#endif
}

static inline long fuser_syscall(long nr, long a, long b, long c)
{
    return fuser_syscall6(nr, a, b, c, 0, 0, 0);
}

#endif /* FINTE_USER_SYSCALL_H */
