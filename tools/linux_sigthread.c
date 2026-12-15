/* Tiny static x86_64 Linux ABI probe (no libc) for per-Thread signal state.
 * Built by the linux-test target and run through `linux linux-sigthread.elf`.
 * A raw clone(CLONE_VM) child verifies inherited signal mask and altstack,
 * changes both, and proves the parent's state is unaffected. */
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

static unsigned slen(const char *s)
{
    unsigned n = 0;
    while (s[n]) {
        n++;
    }
    return n;
}

static void out(const char *s)
{
    sc6(1, 1, (long)s, (long)slen(s), 0, 0, 0);
}

typedef struct {
    u64 sp;
    int flags;
    unsigned pad;
    u64 size;
} stack_t;

static volatile u64 g_child_result;
static volatile u64 g_sig_bit;
static volatile u64 g_main_alt;

long (*volatile g_clone_fn)(void);
static volatile long g_child_status;

#define SYS_MMAP 9
#define SYS_RT_SIGPROCMASK 14
#define SYS_SCHED_YIELD 24
#define SYS_CLONE 56
#define SYS_SIGALTSTACK 131
#define SYS_EXIT_GROUP 231

#define SIG_BLOCK 0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2
#define SIGUSR1_BIT (1ul << 9) /* Linux userspace mask excludes SIGKILL bit */

static long child_main(void)
{
    u64 bit = g_sig_bit;
    u64 q = 0;
    if (sc6(SYS_RT_SIGPROCMASK, SIG_BLOCK, 0, (long)&q, 8, 0, 0) != 0 ||
        q != bit) {
        g_child_result = 1;
        return 1;
    }
    u64 unblock = bit;
    u64 old = 0;
    if (sc6(SYS_RT_SIGPROCMASK, SIG_UNBLOCK, (long)&unblock, (long)&old, 8,
            0, 0) != 0 ||
        old != bit) {
        g_child_result = 2;
        return 2;
    }
    q = 1;
    if (sc6(SYS_RT_SIGPROCMASK, SIG_BLOCK, 0, (long)&q, 8, 0, 0) != 0 ||
        q != 0) {
        g_child_result = 3;
        return 3;
    }
    stack_t cur;
    cur.sp = 0;
    cur.flags = 0;
    cur.pad = 0;
    cur.size = 0;
    if (sc6(SYS_SIGALTSTACK, 0, (long)&cur, 0, 0, 0, 0) != 0) {
        g_child_result = 4;
        return 4;
    }
    /* The clone inherits the creator's altstack, then changes only its own. */
    if (cur.flags != 0 || cur.size != 4096 || cur.sp != g_main_alt) {
        g_child_result = 5;
        return 5;
    }
    u64 alt_base = cur.sp;
    stack_t own;
    own.sp = alt_base + 4096;
    own.flags = 0;
    own.pad = 0;
    own.size = 4096;
    if (sc6(SYS_SIGALTSTACK, (long)&own, 0, 0, 0, 0, 0) != 0) {
        g_child_result = 6;
        return 6;
    }
    cur.sp = 0;
    cur.size = 0;
    if (sc6(SYS_SIGALTSTACK, 0, (long)&cur, 0, 0, 0, 0) != 0 ||
        cur.sp != own.sp || cur.size != 4096) {
        g_child_result = 7;
        return 7;
    }
    g_child_result = 0x600d;
    return 0;
}

static long raw_clone(void *stack_top)
{
    register long rax __asm__("rax") = SYS_CLONE;
    register long rdi __asm__("rdi") = 0x100; /* CLONE_VM */
    register long rsi __asm__("rsi") = (long)stack_top;
    register long rdx __asm__("rdx") = 0;
    register long r10 __asm__("r10") = 0;
    register long r8 __asm__("r8") = 0;
    __asm__ volatile("syscall\n\t"
                     "testq %%rax, %%rax\n\t"
                     "jnz 1f\n\t"
                     "call *g_clone_fn(%%rip)\n\t"
                     "movq %%rax, %%rdi\n\t"
                     "movq $231, %%rax\n\t"
                     "syscall\n\t"
                     "1:\n\t"
                     : "+r"(rax)
                     : "r"(rdi), "r"(rsi), "r"(rdx), "r"(r10), "r"(r8)
                     : "rcx", "r11", "memory");
    return rax;
}

void _start(void)
{
    int ok = 1;
    u64 bit = SIGUSR1_BIT;
    g_sig_bit = bit;
    u64 q = 0;
    if (sc6(SYS_RT_SIGPROCMASK, SIG_BLOCK, (long)&bit, 0, 8, 0, 0) != 0 ||
        sc6(SYS_RT_SIGPROCMASK, SIG_BLOCK, 0, (long)&q, 8, 0, 0) != 0 ||
        q != bit) {
        ok = 0;
    }
    /* Anonymous mmap returns a high user-window address usable by both. */
    long mem = sc6(SYS_MMAP, 0, 131072, 3, 0x22, -1, 0);
    if (mem < 0) {
        ok = 0;
    }
    u64 stack_base = (u64)mem + 131072;
    u64 alt_main = (u64)mem + 8192;
    g_main_alt = alt_main;
    stack_t ss;
    ss.sp = alt_main;
    ss.flags = 0;
    ss.pad = 0;
    ss.size = 4096;
    if (sc6(SYS_SIGALTSTACK, (long)&ss, 0, 0, 0, 0, 0) != 0) {
        ok = 0;
    }
    g_clone_fn = child_main;
    g_child_result = 0xdead;
    long tid = raw_clone((void *)(mem >= 0 ? stack_base : 0));
    if (tid <= 0) {
        ok = 0;
    } else {
        int spins = 0;
        while (g_child_result == 0xdead && spins < 1000000) {
            sc6(SYS_SCHED_YIELD, 0, 0, 0, 0, 0, 0);
            spins++;
        }
        if (g_child_result != 0x600d) {
            ok = 0;
        }
    }
    q = 0;
    if (sc6(SYS_RT_SIGPROCMASK, SIG_BLOCK, 0, (long)&q, 8, 0, 0) != 0 ||
        q != bit) {
        ok = 0;
    }
    stack_t cur;
    cur.sp = 0;
    cur.flags = 0;
    cur.pad = 0;
    cur.size = 0;
    if (sc6(SYS_SIGALTSTACK, 0, (long)&cur, 0, 0, 0, 0) != 0 ||
        cur.sp != alt_main || cur.size != 4096 || cur.flags != 0) {
        ok = 0;
    }
    /* Restore the creator mask and disable its altstack before exit. */
    u64 zero = 0;
    ss.flags = 2; /* SS_DISABLE */
    ss.size = 0;
    ss.sp = 0;
    (void)sc6(SYS_RT_SIGPROCMASK, SIG_SETMASK, (long)&zero, 0, 8, 0, 0);
    (void)sc6(SYS_SIGALTSTACK, (long)&ss, 0, 0, 0, 0, 0);
    if (ok) {
        out("[linux-sigthread] perthread=1 OK\n");
        sc6(SYS_EXIT_GROUP, 0, 0, 0, 0, 0, 0);
    } else {
        out("[linux-sigthread] FAIL\n");
        sc6(SYS_EXIT_GROUP, 1, 0, 0, 0, 0, 0);
    }
    for (;;) {
        __asm__ volatile("pause");
    }
}
