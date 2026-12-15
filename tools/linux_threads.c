/* Raw x86_64 Linux ABI probe for clone(CLONE_VM) relying on native Finte
 * multi-Thread Flows: shared address space/fds, per-Thread registers/TLS and
 * signal state, CLONE_*_SETTID, CLONE_CHILD_CLEARTID futex wake, thread-only
 * SYS_EXIT and process-wide SYS_EXIT_GROUP. */
typedef unsigned long u64;
typedef unsigned int u32;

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
    long sec;
    long nsec;
} timespec_t;

#define SYS_MMAP 9
#define SYS_SCHED_YIELD 24
#define SYS_NANOSLEEP 35
#define SYS_GETPID 39
#define SYS_CLONE 56
#define SYS_FORK 57
#define SYS_EXIT 60
#define SYS_WAIT4 61
#define SYS_ARCH_PRCTL 158
#define SYS_GETTID 186
#define SYS_FUTEX 202
#define SYS_EXIT_GROUP 231

#define ARCH_SET_FS 0x1002ul
#define CLONE_VM 0x00000100ul
#define CLONE_SETTLS 0x00080000ul
#define CLONE_PARENT_SETTID 0x00100000ul
#define CLONE_CHILD_CLEARTID 0x00200000ul
#define CLONE_CHILD_SETTID 0x01000000ul
#define FUTEX_WAIT 0

static volatile u32 g_parent_tid;
static volatile u32 g_child_tid;
static volatile u32 g_child_seen;
static volatile u32 g_child_result;
static volatile u32 g_child_tls_ok;
static volatile u64 g_child_seen_tid;
static volatile u64 g_child_seen_pid;
static volatile u64 g_tls_main_word = 0x1111ull;
static volatile u64 g_tls_child_word = 0x2222ull;
static volatile u64 g_tls_child2_word = 0x4444ull;

static inline u64 read_fs0(void)
{
    u64 v;
    __asm__ volatile("movq %%fs:0, %0" : "=r"(v) : : "memory");
    return v;
}

static long (*volatile g_clone_fn)(void);

static long raw_clone(u64 flags, void *stack_top, void *parent_tid,
                      void *child_tid, u64 tls)
{
    register long rax __asm__("rax") = SYS_CLONE;
    register long rdi __asm__("rdi") = (long)flags;
    register long rsi __asm__("rsi") = (long)stack_top;
    register long rdx __asm__("rdx") = (long)parent_tid;
    register long r10 __asm__("r10") = (long)child_tid;
    register long r8 __asm__("r8") = (long)tls;
    __asm__ volatile("syscall\n\t"
                     "testq %%rax, %%rax\n\t"
                     "jnz 1f\n\t"
                     "call *g_clone_fn(%%rip)\n\t"
                     "movq %%rax, %%rdi\n\t"
                     "movq $60, %%rax\n\t"
                     "syscall\n\t"
                     "1:\n\t"
                     : "+r"(rax)
                     : "r"(rdi), "r"(rsi), "r"(rdx), "r"(r10), "r"(r8)
                     : "rcx", "r11", "memory");
    return rax;
}

static long child_main(void)
{
    u64 tid = (u64)sc6(SYS_GETTID, 0, 0, 0, 0, 0, 0);
    u64 pid = (u64)sc6(SYS_GETPID, 0, 0, 0, 0, 0, 0);
    g_child_seen_tid = tid;
    g_child_seen_pid = pid;
    int tls_ok = read_fs0() == 0x2222ull;
    if (tls_ok &&
        sc6(SYS_ARCH_PRCTL, (long)ARCH_SET_FS,
            (long)&g_tls_child2_word, 0, 0, 0, 0) == 0) {
        tls_ok = read_fs0() == 0x4444ull;
    } else {
        tls_ok = 0;
    }
    g_child_tls_ok = tls_ok ? 1u : 0u;
    __atomic_store_n(&g_child_seen, 1u, __ATOMIC_SEQ_CST);
    /* Give the parent time to enter FUTEX_WAIT so CLONE_CHILD_CLEARTID must
     * actually wake it. */
    timespec_t ts = { 0, 300000000L };
    (void)sc6(SYS_NANOSLEEP, (long)&ts, 0, 0, 0, 0, 0);
    __atomic_store_n(&g_child_result, 0x600du, __ATOMIC_SEQ_CST);
    return 7;
}

static long group_child(void)
{
    timespec_t ts = { 1, 0 };
    for (int i = 0; i < 3; i++) {
        (void)sc6(SYS_NANOSLEEP, (long)&ts, 0, 0, 0, 0, 0);
    }
    return 9;
}

void _start(void)
{
    int ok = 1;
    if (sc6(SYS_ARCH_PRCTL, (long)ARCH_SET_FS, (long)&g_tls_main_word,
            0, 0, 0, 0) != 0) {
        ok = 0;
    }
    long mem = sc6(SYS_MMAP, 0, 131072, 3, 0x22, -1, 0);
    if (mem < 0) {
        ok = 0;
    }
    void *stack_top = (void *)((u64)mem + 131072u);
    g_clone_fn = child_main;
    g_child_result = 0xdead;
    g_child_seen = 0;
    g_parent_tid = 0;
    g_child_tid = 0;
    u64 flags = CLONE_VM | CLONE_SETTLS | CLONE_PARENT_SETTID |
                CLONE_CHILD_CLEARTID | CLONE_CHILD_SETTID;
    long tid = raw_clone(flags, stack_top, (void *)&g_parent_tid,
                         (void *)&g_child_tid, (u64)&g_tls_child_word);
    if (tid <= 0) {
        ok = 0;
    } else if (ok) {
        if (g_parent_tid != (u32)tid || g_child_tid != (u32)tid) {
            ok = 0;
        }
        int spins = 0;
        while (__atomic_load_n(&g_child_seen, __ATOMIC_SEQ_CST) == 0 &&
               spins < 2000000) {
            (void)sc6(SYS_SCHED_YIELD, 0, 0, 0, 0, 0, 0);
            spins++;
        }
        if (__atomic_load_n(&g_child_seen, __ATOMIC_SEQ_CST) == 0) {
            ok = 0;
        }
        if (ok) {
            timespec_t ts = { 2, 0 };
            long fr = sc6(SYS_FUTEX, (long)&g_child_tid,
                          (long)FUTEX_WAIT, (long)(u32)tid, (long)&ts,
                          0, 0);
            if (fr != 0) {
                ok = 0;
            }
        }
        if (g_child_tid != 0) {
            ok = 0;
        }
        if (__atomic_load_n(&g_child_result, __ATOMIC_SEQ_CST) != 0x600du) {
            ok = 0;
        }
        u64 pid = (u64)sc6(SYS_GETPID, 0, 0, 0, 0, 0, 0);
        if (g_child_seen_tid != (u64)tid || g_child_seen_pid != pid ||
            !g_child_tls_ok) {
            ok = 0;
        }
        if (read_fs0() != 0x1111ull) {
            ok = 0;
        }
    }

    /* exit_group from the main Thread must terminate a sibling Thread and
     * report the exit_group code; a thread-only exit would leave the sibling
     * to finish its 3-second sleep and report code 9 instead. */
    if (ok) {
        long mem2 = sc6(SYS_MMAP, 0, 131072, 3, 0x22, -1, 0);
        if (mem2 < 0) {
            ok = 0;
        } else {
            (void)sc6(SYS_ARCH_PRCTL, (long)ARCH_SET_FS, 0, 0, 0, 0, 0);
            long fpid = sc6(SYS_FORK, 0, 0, 0, 0, 0, 0);
            if (fpid == 0) {
                g_clone_fn = group_child;
                long ctid = raw_clone(
                    CLONE_VM, (void *)((u64)mem2 + 131072u), 0, 0, 0);
                if (ctid <= 0) {
                    (void)sc6(SYS_EXIT_GROUP, 43, 0, 0, 0, 0, 0);
                }
                (void)sc6(SYS_EXIT_GROUP, 42, 0, 0, 0, 0, 0);
                for (;;) {
                    __asm__ volatile("pause");
                }
            }
            if (fpid <= 0) {
                ok = 0;
            } else {
                int status = 0;
                long w = sc6(SYS_WAIT4, fpid, (long)&status, 0, 0, 0, 0);
                if (w != fpid || ((status >> 8) & 0xff) != 42) {
                    ok = 0;
                }
            }
        }
    }

    if (ok) {
        out("[linux-threads] clone_flow=1 tid=1 tls=1 clear_tid=1 "
            "exit_group=1 OK\n");
        (void)sc6(SYS_EXIT_GROUP, 0, 0, 0, 0, 0, 0);
    } else {
        out("[linux-threads] FAIL\n");
        (void)sc6(SYS_EXIT_GROUP, 1, 0, 0, 0, 0, 0);
    }
    for (;;) {
        __asm__ volatile("pause");
    }
}
