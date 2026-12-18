/* Raw x86_64 Linux ABI probe for ring-3 compatibility syscall gaps closed
 * by the conformance pass: dup, dup2, fcntl, readv, pread64, pwrite64,
 * gettimeofday, readlink (EINVAL, no symlinks), plus adjacent query/IO
 * surfaces. */
typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;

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

static int memeq(const void *a, const void *b, unsigned n)
{
    const u8 *x = (const u8 *)a;
    const u8 *y = (const u8 *)b;
    for (unsigned i = 0; i < n; i++) {
        if (x[i] != y[i]) {
            return 0;
        }
    }
    return 1;
}

typedef struct {
    u64 base;
    u64 len;
} iovec_t;

typedef struct {
    u64 sec;
    u64 usec;
} timeval_t;

typedef struct {
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
    char domain[65];
} utsname_t;

typedef struct {
    u64 dev;
    u64 ino;
    u64 nlink;
    u32 mode;
    u32 uid;
    u32 gid;
    u32 pad0;
    u64 rdev;
    u64 size;
    u64 blksize;
    u64 blocks;
    long atime_sec;
    long atime_nsec;
    long mtime_sec;
    long mtime_nsec;
    long ctime_sec;
    long ctime_nsec;
    long unused[3];
} lx_stat_t;

#define SYS_read 0
#define SYS_write 1
#define SYS_close 3
#define SYS_ioctl 16
#define SYS_fstat 5
#define SYS_lseek 8
#define SYS_mmap 9
#define SYS_munmap 11
#define SYS_readv 19
#define SYS_writev 20
#define SYS_pwrite64 18
#define SYS_pread64 17
#define SYS_getpid 39
#define SYS_sched_yield 24
#define SYS_dup 32
#define SYS_dup2 33
#define SYS_gettimeofday 96
#define SYS_uname 63
#define SYS_fcntl 72
#define SYS_readlink 89
#define SYS_getuid 102
#define SYS_getgid 104
#define SYS_geteuid 107
#define SYS_getegid 108
#define SYS_getppid 110
#define SYS_arch_prctl 158
#define SYS_gettid 186
#define SYS_getrandom 318
#define SYS_clock_gettime 228
#define SYS_clock_getres 229
#define SYS_openat 257
#define SYS_newfstatat 262
#define SYS_exit_group 231

#define AT_FDCWD -100
#define O_RDONLY 0
#define O_RDWR 2
#define O_CREAT 0x40
#define O_TRUNC 0x200
#define F_DUPFD 0
#define F_GETFD 1
#define F_SETFD 2
#define F_GETFL 3
#define FD_CLOEXEC 1
#define EINVAL 22
#define EBADF 9
#define EFAULT 14

static char g_buf_a[64];
static char g_buf_b[64];
static char g_buf_c[64];
static const char *g_stage = "init";

static int run(void)
{
    int ok = 1;

    g_stage = "gettimeofday";
    timeval_t tv = { 0, 0 };
    u64 tz = 0x1111;
    long r = sc6(SYS_gettimeofday, (long)&tv, (long)&tz, 0, 0, 0, 0);
    if (r != 0 || tv.usec >= 1000000ull || tz != 0) {
        ok = 0;
    }
    if (sc6(SYS_gettimeofday, 0x1000, 0, 0, 0, 0, 0) != -EFAULT ||
        sc6(SYS_gettimeofday, 0, 0, 0, 0, 0, 0) != 0) {
        ok = 0;
    }

    if (!ok) {
        return 0;
    }
    g_stage = "ids";
    long pid = sc6(SYS_getpid, 0, 0, 0, 0, 0, 0);
    if (pid <= 0 || sc6(SYS_gettid, 0, 0, 0, 0, 0, 0) != pid ||
        sc6(SYS_getuid, 0, 0, 0, 0, 0, 0) != 0 ||
        sc6(SYS_geteuid, 0, 0, 0, 0, 0, 0) != 0 ||
        sc6(SYS_getgid, 0, 0, 0, 0, 0, 0) != 0 ||
        sc6(SYS_getegid, 0, 0, 0, 0, 0, 0) != 0 ||
        sc6(SYS_getppid, 0, 0, 0, 0, 0, 0) < 0) {
        ok = 0;
    }

    if (!ok) {
        return 0;
    }
    g_stage = "uname";
    utsname_t un;
    for (unsigned i = 0; i < sizeof(un); i++) {
        ((u8 *)&un)[i] = 0;
    }
    if (sc6(SYS_uname, (long)&un, 0, 0, 0, 0, 0) != 0 ||
        un.sysname[0] != 'L' || un.machine[0] != 'x' ||
        un.machine[1] != '8' || un.machine[2] != '6') {
        ok = 0;
    }

    if (!ok) {
        return 0;
    }
    g_stage = "open/stat/readv/pread/dup";
    long fd = sc6(SYS_openat, AT_FDCWD, (long)"/hello.txt", O_RDONLY, 0, 0, 0);
    if (fd < 3) {
        ok = 0;
    } else {
        lx_stat_t st;
        if (sc6(SYS_newfstatat, AT_FDCWD, (long)"/hello.txt", (long)&st,
                0, 0, 0) != 0 || st.size == 0) {
            ok = 0;
        }
        if (sc6(SYS_lseek, fd, 0, 0, 0, 0, 0) != 0) {
            ok = 0;
        }
        iovec_t iov[2];
        iov[0].base = (u64)g_buf_a;
        iov[0].len = 3;
        iov[1].base = (u64)g_buf_b;
        iov[1].len = 3;
        long n = sc6(SYS_readv, fd, (long)iov, 2, 0, 0, 0);
        if (n != 6 || !memeq(g_buf_a, "Hel", 3) ||
            !memeq(g_buf_b, "lo ", 3)) {
            ok = 0;
        }

        long pread_n = sc6(SYS_pread64, fd, (long)g_buf_c, 5, 1, 0, 0);
        if (pread_n != 5 || !memeq(g_buf_c, "ello ", 5)) {
            ok = 0;
        }
        /* pread64 must not move the shared open-file offset. */
        if (sc6(SYS_lseek, fd, 0, 1, 0, 0, 0) != 6) {
            ok = 0;
        }

        long dupfd = sc6(SYS_dup, fd, 0, 0, 0, 0, 0);
        if (dupfd < 3) {
            ok = 0;
        } else {
            if (sc6(SYS_fcntl, dupfd, F_GETFD, 0, 0, 0, 0) != 0) {
                ok = 0;
            }
            if (sc6(SYS_fcntl, dupfd, F_SETFD, FD_CLOEXEC, 0, 0, 0) != 0 ||
                sc6(SYS_fcntl, dupfd, F_GETFD, 0, 0, 0, 0) != FD_CLOEXEC ||
                sc6(SYS_fcntl, dupfd, F_GETFL, 0, 0, 0, 0) < 0) {
                ok = 0;
            }
            if (sc6(SYS_dup2, dupfd, 9, 0, 0, 0, 0) != 9 ||
                sc6(SYS_fcntl, 9, F_GETFD, 0, 0, 0, 0) < 0) {
                ok = 0;
            }
            (void)sc6(SYS_close, 9, 0, 0, 0, 0, 0);
            (void)sc6(SYS_close, dupfd, 0, 0, 0, 0, 0);
        }
        if (sc6(SYS_dup, 200, 0, 0, 0, 0, 0) != -EBADF ||
            sc6(SYS_dup2, 200, 9, 0, 0, 0, 0) != -EBADF ||
            sc6(SYS_dup2, fd, fd, 0, 0, 0, 0) != fd ||
            sc6(SYS_fcntl, 200, F_GETFD, 0, 0, 0, 0) != -EBADF ||
            sc6(SYS_fcntl, 200, 99, 0, 0, 0, 0) != -EBADF ||
            sc6(SYS_fcntl, fd, 99, 0, 0, 0, 0) != -EINVAL ||
            sc6(SYS_fcntl, fd, F_DUPFD, -1, 0, 0, 0) != -EINVAL ||
            (sc6(SYS_fcntl, fd, F_GETFL, 0, 0, 0, 0) & 3) != 0) {
            ok = 0;
        }
        g_stage = "io-fault";
        iovec_t bad_iov;
        bad_iov.base = 0x1000;
        bad_iov.len = 4;
        if (sc6(SYS_read, fd, 0x1000, 4, 0, 0, 0) != -EFAULT ||
            sc6(SYS_readv, fd, 0x1000, 1, 0, 0, 0) != -EFAULT ||
            sc6(SYS_readv, fd, (long)&bad_iov, 1, 0, 0, 0) != -EFAULT ||
            sc6(SYS_openat, AT_FDCWD, 0x1000, O_RDONLY, 0, 0, 0) != -EFAULT ||
            sc6(SYS_pread64, fd, 0x1000, 4, 0, 0, 0) != -EFAULT ||
            sc6(SYS_pread64, fd, (long)g_buf_c, 4, -1, 0, 0) != -EINVAL) {
            ok = 0;
        }
        u64 edge_ts[2] = { 0, 0 };
        if (sc6(SYS_lseek, fd, 0, 9, 0, 0, 0) != -EINVAL ||
            sc6(SYS_lseek, fd, -1, 0, 0, 0, 0) != -EINVAL ||
            sc6(SYS_lseek, 0x100000000ll, 0, 0, 0, 0, 0) != -EBADF ||
            sc6(SYS_close, 0x100000000ll, 0, 0, 0, 0, 0) != -EBADF ||
            sc6(SYS_dup, 0x100000000ll, 0, 0, 0, 0, 0) != -EBADF ||
            sc6(SYS_dup2, fd, 0x100000000ll, 0, 0, 0, 0) != -EBADF ||
            sc6(SYS_dup2, 0x100000000ll, 9, 0, 0, 0, 0) != -EBADF ||
            sc6(SYS_fstat, 0x100000000ll, (long)&st, 0, 0, 0, 0) != -EBADF ||
            sc6(SYS_fstat, fd, 0x1000, 0, 0, 0, 0) != -EFAULT ||
            sc6(SYS_newfstatat, AT_FDCWD, 0x1000, (long)&st, 0, 0, 0) != -EFAULT ||
            sc6(SYS_uname, 0x1000, 0, 0, 0, 0, 0) != -EFAULT ||
            sc6(SYS_clock_getres, 999, (long)edge_ts, 0, 0, 0, 0) != -EINVAL ||
            sc6(SYS_clock_getres, 0, 0, 0, 0, 0, 0) != 0 ||
            sc6(SYS_ioctl, 200, 0x5401, (long)g_buf_a, 0, 0, 0) != -EBADF ||
            sc6(SYS_gettimeofday, (long)&tv, 0x1000, 0, 0, 0, 0) != -EFAULT) {
            ok = 0;
        }
        (void)sc6(SYS_close, fd, 0, 0, 0, 0, 0);
    }

    if (!ok) {
        return 0;
    }
    g_stage = "pwrite-open";
    long wfd = sc6(SYS_openat, AT_FDCWD, (long)"/linux-conform.tmp",
                   O_RDWR | O_CREAT | O_TRUNC, 0, 0, 0);
    if (wfd < 3) {
        return 0;
    }
    g_stage = "pwrite-edge";
    {
        iovec_t bad_iov;
        bad_iov.base = 0x1000;
        bad_iov.len = 4;
        if ((sc6(SYS_fcntl, wfd, F_GETFL, 0, 0, 0, 0) & 3) != O_RDWR ||
            sc6(SYS_write, wfd, 0x1000, 4, 0, 0, 0) != -EFAULT ||
            sc6(SYS_writev, wfd, 0x1000, 1, 0, 0, 0) != -EFAULT ||
            sc6(SYS_writev, wfd, (long)&bad_iov, 1, 0, 0, 0) != -EFAULT ||
            sc6(SYS_write, 200, 0x1000, 4, 0, 0, 0) != -EBADF ||
            sc6(SYS_pwrite64, wfd, 0x1000, 4, 0, 0, 0) != -EFAULT ||
            sc6(SYS_pwrite64, wfd, (long)"!", 1, -1, 0, 0) != -EINVAL) {
            return 0;
        }
    }
    g_stage = "pwrite";
    if (sc6(SYS_pwrite64, wfd, (long)"hello", 5, 0, 0, 0) != 5 ||
        sc6(SYS_pwrite64, wfd, (long)"!", 1, 4, 0, 0) != 1) {
        return 0;
    }
    g_stage = "pread-ret";
    for (unsigned i = 0; i < sizeof(g_buf_a); i++) {
        g_buf_a[i] = 0;
    }
    long pn = sc6(SYS_pread64, wfd, (long)g_buf_a, 5, 0, 0, 0);
    if (pn != 5) {
        return 0;
    }
    g_stage = "pread-data";
    if (!memeq(g_buf_a, "hell!", 5)) {
        return 0;
    }
    g_stage = "pwrite-offset";
    if (sc6(SYS_lseek, wfd, 0, 1, 0, 0, 0) != 0) {
        return 0;
    }
    (void)sc6(SYS_close, wfd, 0, 0, 0, 0, 0);

    if (!ok) {
        return 0;
    }
    g_stage = "readlink";
    if (sc6(SYS_readlink, (long)"/hello.txt", (long)g_buf_a, 16, 0, 0, 0) !=
        -EINVAL) {
        ok = 0;
    }

    if (!ok) {
        return 0;
    }
    g_stage = "getrandom";
    u64 rnd = 0;
    if (sc6(SYS_getrandom, 0x1000, 4, 0, 0, 0, 0) != -EFAULT ||
        sc6(SYS_getrandom, (long)&rnd, 8, 0, 0, 0, 0) != 8) {
        return 0;
    }
    g_stage = "clock_gettime";
    u64 ts[2] = { 0, 0 };
    if (sc6(SYS_clock_gettime, 0, (long)ts, 0, 0, 0, 0) != 0 ||
        sc6(SYS_clock_gettime, 999, (long)ts, 0, 0, 0, 0) != -EINVAL) {
        return 0;
    }
    g_stage = "clock_getres";
    if (sc6(SYS_clock_getres, 0, (long)ts, 0, 0, 0, 0) != 0) {
        return 0;
    }
    g_stage = "sched_yield";
    if (sc6(SYS_sched_yield, 0, 0, 0, 0, 0, 0) != 0) {
        return 0;
    }
    g_stage = "arch_prctl";
    if (sc6(SYS_arch_prctl, 0x1004, 0, 0, 0, 0, 0) != -EINVAL) {
        return 0;
    }

    return ok;
}

void _start(void)
{
    int ok = run();
    if (ok) {
        out("[linux-conform] edge=OK\n");
        out("[linux-conform] gap-syscalls=8 OK\n");
        sc6(SYS_exit_group, 0, 0, 0, 0, 0, 0);
    } else {
        out("[linux-conform] FAIL ");
        out(g_stage);
        out("\n");
        sc6(SYS_exit_group, 1, 0, 0, 0, 0, 0);
    }
    for (;;) {
    }
}
