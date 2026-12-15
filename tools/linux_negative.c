/* Tiny static x86_64 Linux ABI negative probe (no libc).
 * Built by the linux-test target and run through `linux linux_negative.elf`.
 * Checks unsupported syscall, invalid user pointer, path escape rejection and
 * GS rejection for the compatibility runtime boundary. */
typedef unsigned long u64;

static long sc6(long nr, long a0, long a1, long a2, long a3, long a4, long a5)
{
    register long rax __asm__("rax") = nr;
    register long rdi __asm__("rdi") = a0;
    register long rsi __asm__("rsi") = a1;
    register long rdx __asm__("rdx") = a2;
    register long r10 __asm__("r10") = a3;
    register long r8 __asm__("r8") = a4;
    register long r9 __asm__("r9") = a5;
    __asm__ volatile("syscall"
                     : "+r"(rax)
                     : "r"(rdi), "r"(rsi), "r"(rdx), "r"(r10), "r"(r8),
                       "r"(r9)
                     : "rcx", "r11", "memory");
    return rax;
}

static long sc1(long nr, long a0)
{
    return sc6(nr, a0, 0, 0, 0, 0, 0);
}

static unsigned slen(const char *s)
{
    unsigned n = 0;
    while (s[n]) {
        n++;
    }
    return n;
}

static void write_str(const char *s)
{
    sc6(1, 1, (long)s, (long)slen(s), 0, 0, 0);
}

static void out(const char *s)
{
    write_str(s);
}

static long gate_native_exit(void)
{
    long ret;
    __asm__ volatile("mov $60, %%rax\n\t"
                     "xor %%rdi, %%rdi\n\t"
                     "int $0x80\n\t"
                     : "=a"(ret)
                     :
                     : "rdi", "rcx", "r11", "memory");
    return ret;
}

void _start(void)
{
    int ok = 1;
    /* Unknown syscall returns -ENOSYS (-38). */
    if (sc1(999, 0) != -38) {
        ok = 0;
    }
    /* Invalid user pointer to uname returns -EFAULT (-14). */
    if (sc1(63, 16) != -14) {
        ok = 0;
    }
    /* Missing path and .. escape both fail closed. */
    if (sc6(257, -100, (long)"/missing-sdk-path", 0, 0, 0, 0) >= 0) {
        ok = 0;
    }
    if (sc6(257, -100, (long)"/../hello.txt", 0, 0, 0, 0) >= 0) {
        ok = 0;
    }
    /* The kernel owns GS; ARCH_SET_GS is rejected with -EINVAL (-22). */
    if (sc6(158, 0x1001, 0, 0, 0, 0, 0) != -22) {
        ok = 0;
    }
    /* A Linux-persona flow executing int 0x80 must not reach the native
     * syscall table (native exit is nr 60; the gate must return -1). */
    if (gate_native_exit() != -1) {
        ok = 0;
    }
    if (ok) {
        out("[linux-neg] enosys=1 efault=1 escape=1 arch_gs=1 gate=1 OK\n");
        sc1(231, 0);
    } else {
        out("[linux-neg] FAIL\n");
        sc1(231, 1);
    }
    for (;;) {
        __asm__ volatile("pause");
    }
}
