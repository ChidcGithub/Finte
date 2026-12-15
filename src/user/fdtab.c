/* General descriptor-table test: dynamic slots, dup/dup2/fcntl(F_DUPFD),
 * shared offsets, fork/fork+exec inheritance and close-on-exec. */
#include "syscall.h"

#define SYS_WRITE 1
#define SYS_READ 3
#define SYS_OPEN 4
#define SYS_CLOSE 5
#define SYS_LSEEK 6
#define SYS_FORK 9
#define SYS_EXEC 10
#define SYS_WRITE_FD 14
#define SYS_PIPE 21
#define SYS_DUP 32
#define SYS_DUP2 33
#define SYS_WAITPID 40
#define SYS_EXIT 60
#define SYS_FCNTL 72
#define SYS_SLEEP 201
#define SYS_CAP_MASK_TYPE 35
#define CAP_TYPE_CONSOLE 1

#define F_DUPFD 0
#define F_GETFD 1
#define F_SETFD 2
#define F_GETFL 3
#define FD_CLOEXEC 1
#define FPROC_OPEN_READ 1
#define FPROC_OPEN_WRITE 2
#define FPROC_OPEN_CREATE 4
#define FPROC_OPEN_TRUNC 8

static long sc(long nr, long a, long b, long c)
{
    return fuser_syscall(nr, a, b, c);
}

static void print(const char *s)
{
    long n = 0;
    while (s[n]) {
        n++;
    }
    sc(SYS_WRITE, (long)s, n, 0);
}

#define WIFEXITED(s) (((s) & 0x7F) == 0)
#define WEXITSTATUS(s) (((s) >> 8) & 0xFF)

static int open_read(void)
{
    return (int)sc(SYS_OPEN, (long)"hello.txt", FPROC_OPEN_READ, 9);
}

static int make_path(char *buf, const char *root, const char *name)
{
    int n = 0;
    while (*root) {
        buf[n++] = *root++;
    }
    buf[n++] = '/';
    while (*name) {
        buf[n++] = *name++;
    }
    buf[n] = 0;
    return n;
}

static int number_path(char *buf, const char *root, int idx)
{
    char digits[8];
    int d = 0;
    if (idx == 0) {
        digits[d++] = '0';
    } else {
        while (idx > 0) {
            digits[d++] = (char)('0' + idx % 10);
            idx /= 10;
        }
    }
    char name[12];
    int n = 0;
    name[n++] = 'f';
    name[n++] = 'd';
    while (d > 0) {
        name[n++] = digits[--d];
    }
    name[n] = 0;
    return make_path(buf, root, name);
}

/* Open 80 independent disk files. Before the fd table was decoupled from
 * capability slots this failed at the 32-slot capability limit. */
static int disk_table_test(const char *root)
{
    char path[64];
    int disk_ok = 1;
    for (int i = 0; i < 80; i++) {
        number_path(path, root, i);
        int len = 0;
        while (path[len]) {
            len++;
        }
        int fd = (int)sc(SYS_OPEN, (long)path,
                         FPROC_OPEN_WRITE | FPROC_OPEN_CREATE |
                             FPROC_OPEN_TRUNC,
                         len);
        if (fd < 0) {
            disk_ok = 0;
            break;
        }
        sc(SYS_CLOSE, fd, 0, 0);
    }

    int fds[80];
    int count = 0;
    if (disk_ok) {
        for (int i = 0; i < 80; i++) {
            number_path(path, root, i);
            int len = 0;
            while (path[len]) {
                len++;
            }
            int fd = (int)sc(SYS_OPEN, (long)path, FPROC_OPEN_READ, len);
            if (fd < 0) {
                disk_ok = 0;
                break;
            }
            fds[count++] = fd;
        }
        for (int i = 0; i < count; i++) {
            sc(SYS_CLOSE, fds[i], 0, 0);
        }
        disk_ok = disk_ok && count == 80;
    }
    return disk_ok;
}

static int read_one(int fd, unsigned char expect)
{
    unsigned char c = 0;
    long n = sc(SYS_READ, fd, (long)&c, 1);
    return n == 1 && c == expect;
}

/* A malformed native ELF must be rejected without replacing the caller. */
static int malformed_elf_test(const char *root)
{
    char path[64];
    int len = make_path(path, root, "bad_elf");
    static const unsigned char bad_elf[32] = {
        0x7f, 'E', 'L', 'F', 2, 1, 1, 0,
        0, 0, 0, 0, 0, 0, 0, 0,
        0x7f, 0xff, 0xff, 0xff, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0
    };
    int fd = (int)sc(SYS_OPEN, (long)path,
                     FPROC_OPEN_WRITE | FPROC_OPEN_CREATE | FPROC_OPEN_TRUNC,
                     len);
    if (fd < 0) {
        return 0;
    }
    long put = sc(SYS_WRITE_FD, fd, (long)bad_elf, (long)sizeof(bad_elf));
    sc(SYS_CLOSE, fd, 0, 0);
    if (put != (long)sizeof(bad_elf)) {
        return 0;
    }
    long rc = sc(SYS_EXEC, (long)path, len, 0);
    return rc < 0;
}

static unsigned char pipe_buf[4096];
static unsigned char pipe_sink[4096];

/* Event-driven pipe waits: reader blocks for data and EOF, writer blocks for
 * space, and closing the last endpoint wakes the opposite side. */
static int pipe_wait_test(void)
{
    int p[2];
    int ok = 1;

    /* Reader waits for data, then for the last writer to close. */
    ok = ok && sc(SYS_PIPE, (long)p, 0, 0) == 0;
    long pid = sc(SYS_FORK, 0, 0, 0);
    if (pid == 0) {
        sc(SYS_CLOSE, p[0], 0, 0);
        sc(SYS_SLEEP, 2000000, 0, 0);
        sc(SYS_WRITE_FD, p[1], (long)"Z", 1);
        sc(SYS_CLOSE, p[1], 0, 0);
        sc(SYS_EXIT, 0, 0, 0);
        for (;;) {
        }
    }
    sc(SYS_CLOSE, p[1], 0, 0);
    unsigned char c = 0;
    ok = ok && sc(SYS_READ, p[0], (long)&c, 1) == 1 && c == 'Z';
    ok = ok && sc(SYS_READ, p[0], (long)&c, 1) == 0;
    sc(SYS_CLOSE, p[0], 0, 0);
    int status = -1;
    ok = ok && pid > 0 &&
         sc(SYS_WAITPID, pid, (long)&status, 0) == pid &&
         WIFEXITED(status) && WEXITSTATUS(status) == 0;

    /* Writer blocks when the 4 KiB pipe is full and wakes when the reader
     * drains space. */
    ok = ok && sc(SYS_PIPE, (long)p, 0, 0) == 0;
    pid = sc(SYS_FORK, 0, 0, 0);
    if (pid == 0) {
        sc(SYS_CLOSE, p[1], 0, 0);
        sc(SYS_SLEEP, 2000000, 0, 0);
        long got = sc(SYS_READ, p[0], (long)pipe_sink, 4096);
        int zero = got == 4096;
        for (int i = 0; zero && i < 4096; i++) {
            if (pipe_sink[i] != 0) {
                zero = 0;
            }
        }
        /* Leave the reader open long enough for the woken writer to place its
         * final byte. */
        sc(SYS_SLEEP, 2000000, 0, 0);
        sc(SYS_CLOSE, p[0], 0, 0);
        sc(SYS_EXIT, zero ? 0 : 43, 0, 0);
        for (;;) {
        }
    }
    sc(SYS_CLOSE, p[0], 0, 0);
    ok = ok && sc(SYS_WRITE_FD, p[1], (long)pipe_buf, 4096) == 4096;
    ok = ok && sc(SYS_WRITE_FD, p[1], (long)"Y", 1) == 1;
    sc(SYS_CLOSE, p[1], 0, 0);
    status = -1;
    ok = ok && pid > 0 &&
         sc(SYS_WAITPID, pid, (long)&status, 0) == pid &&
         WIFEXITED(status) && WEXITSTATUS(status) == 0;

    /* Closing the last reader wakes a writer blocked on a full pipe. */
    ok = ok && sc(SYS_PIPE, (long)p, 0, 0) == 0;
    pid = sc(SYS_FORK, 0, 0, 0);
    if (pid == 0) {
        sc(SYS_CLOSE, p[1], 0, 0);
        sc(SYS_SLEEP, 2000000, 0, 0);
        sc(SYS_CLOSE, p[0], 0, 0);
        sc(SYS_EXIT, 0, 0, 0);
        for (;;) {
        }
    }
    sc(SYS_CLOSE, p[0], 0, 0);
    ok = ok && sc(SYS_WRITE_FD, p[1], (long)pipe_buf, 4096) == 4096;
    long blocked = sc(SYS_WRITE_FD, p[1], (long)"Y", 1);
    ok = ok && blocked < 0;
    sc(SYS_CLOSE, p[1], 0, 0);
    status = -1;
    ok = ok && pid > 0 &&
         sc(SYS_WAITPID, pid, (long)&status, 0) == pid &&
         WIFEXITED(status) && WEXITSTATUS(status) == 0;
    return ok;
}

void _start(void)
{
    int ok = 1;
    unsigned char c;

    /* dup shares the offset; dup2 targets an exact fd; F_DUPFD obeys its
     * minimum and all descriptors keep reading from the same position. */
    int base = open_read();
    ok = ok && base >= 0 && read_one(base, 'H');
    int dupfd = (int)sc(SYS_DUP, base, 0, 0);
    ok = ok && dupfd >= 0 && dupfd != base;
    ok = ok && read_one(dupfd, 'e');
    ok = ok && read_one(base, 'l');
    ok = ok && sc(SYS_LSEEK, base, 0, 1) == 3;

    int exact = (int)sc(SYS_DUP2, base, 20, 0);
    ok = ok && exact == 20 && read_one(20, 'l');
    ok = ok && sc(SYS_CLOSE, base, 0, 0) == 0;
    ok = ok && read_one(20, 'o');

    int high = (int)sc(SYS_FCNTL, 20, F_DUPFD, 40);
    ok = ok && high >= 40 && read_one(high, ' ');
    ok = ok && sc(SYS_FCNTL, 20, F_GETFD, 0) == 0;
    ok = ok && sc(SYS_FCNTL, 20, F_SETFD, FD_CLOEXEC) == 0;
    ok = ok && sc(SYS_FCNTL, 20, F_GETFD, 0) == FD_CLOEXEC;
    ok = ok && sc(SYS_FCNTL, 20, F_SETFD, 0) == 0;
    ok = ok && (sc(SYS_FCNTL, 20, F_GETFL, 0) & FPROC_OPEN_READ) != 0;
    ok = ok && sc(SYS_CLOSE, 20, 0, 0) == 0;
    ok = ok && sc(SYS_CLOSE, high, 0, 0) == 0;
    ok = ok && sc(SYS_CLOSE, dupfd, 0, 0) == 0;

    /* Grow past the old 16-entry table, then reuse the lowest slot. */
    int fds[80];
    int count = 0;
    int grew = 1;
    for (int i = 0; i < 80; i++) {
        fds[i] = -1;
    }
    for (int i = 0; i < 80; i++) {
        int fd = open_read();
        if (fd < 0) {
            grew = 0;
            break;
        }
        fds[count++] = fd;
    }
    ok = ok && grew && count == 80 && fds[39] > 15;
    for (int i = 0; i < count; i++) {
        ok = ok && sc(SYS_CLOSE, fds[i], 0, 0) == 0;
    }
    int reuse = open_read();
    ok = ok && reuse == 3;
    ok = ok && sc(SYS_CLOSE, reuse, 0, 0) == 0;

    /* A fork child shares the open-file description and its offset. */
    int shared = open_read();
    ok = ok && read_one(shared, 'H') && read_one(shared, 'e') &&
         read_one(shared, 'l');
    long pid = sc(SYS_FORK, 0, 0, 0);
    if (pid == 0) {
        unsigned char x = 0;
        long n = sc(SYS_READ, shared, (long)&x, 1);
        long n2 = sc(SYS_READ, shared, (long)&x, 1);
        sc(SYS_EXIT, (n == 1 && n2 == 1) ? 42 : 1, 0, 0);
        for (;;) {
        }
    }
    int status = -1;
    long w = sc(SYS_WAITPID, pid, (long)&status, 0);
    ok = ok && pid > 0 && w == pid && WIFEXITED(status) &&
         WEXITSTATUS(status) == 42;
    ok = ok && read_one(shared, ' ');
    ok = ok && sc(SYS_CLOSE, shared, 0, 0) == 0;

    /* Closing in the child does not close the parent's descriptor. */
    int kept = open_read();
    ok = ok && read_one(kept, 'H');
    pid = sc(SYS_FORK, 0, 0, 0);
    if (pid == 0) {
        sc(SYS_CLOSE, kept, 0, 0);
        sc(SYS_EXIT, 0, 0, 0);
        for (;;) {
        }
    }
    status = -1;
    w = sc(SYS_WAITPID, pid, (long)&status, 0);
    ok = ok && pid > 0 && w == pid && WIFEXITED(status) &&
         WEXITSTATUS(status) == 0;
    ok = ok && read_one(kept, 'e');
    ok = ok && sc(SYS_CLOSE, kept, 0, 0) == 0;

    /* Exec preserves descriptors and their shared offset. */
    int inherited = open_read();
    ok = ok && inherited >= 0;
    for (int i = 0; i < 5; i++) {
        ok = ok && sc(SYS_READ, inherited, (long)&c, 1) == 1;
    }
    ok = ok && c == 'o';
    ok = ok && sc(SYS_DUP2, inherited, 9, 0) == 9;
    static const char helper[] = "fdchild.elf";
    pid = sc(SYS_FORK, 0, 0, 0);
    if (pid == 0) {
        sc(SYS_EXEC, (long)helper, sizeof(helper) - 1, 0);
        sc(SYS_EXIT, 0x7F, 0, 0);
        for (;;) {
        }
    }
    status = -1;
    w = sc(SYS_WAITPID, pid, (long)&status, 0);
    ok = ok && pid > 0 && w == pid && WIFEXITED(status) &&
         WEXITSTATUS(status) == ' ';
    ok = ok && read_one(inherited, 'f');
    ok = ok && sc(SYS_CLOSE, inherited, 0, 0) == 0;

    /* FD_CLOEXEC closes only the child's copy on exec. */
    int cloexec = open_read();
    ok = ok && cloexec >= 0 && sc(SYS_LSEEK, cloexec, 0, 0) == 0;
    ok = ok && sc(SYS_DUP2, cloexec, 9, 0) == 9;
    ok = ok && sc(SYS_FCNTL, 9, F_SETFD, FD_CLOEXEC) == 0;
    pid = sc(SYS_FORK, 0, 0, 0);
    if (pid == 0) {
        sc(SYS_EXEC, (long)helper, sizeof(helper) - 1, 0);
        sc(SYS_EXIT, 0x7F, 0, 0);
        for (;;) {
        }
    }
    status = -1;
    w = sc(SYS_WAITPID, pid, (long)&status, 0);
    ok = ok && pid > 0 && w == pid && WIFEXITED(status) &&
         WEXITSTATUS(status) == 0;
    ok = ok && read_one(9, 'H');
    ok = ok && sc(SYS_CLOSE, 9, 0, 0) == 0;
    ok = ok && sc(SYS_CLOSE, cloexec, 0, 0) == 0;

    int pipe_ok = pipe_wait_test();
    print(pipe_ok ? "[fdtab] pipe=OK\n" : "[fdtab] pipe=FAIL\n");
    ok = ok && pipe_ok;

    /* If a writable filesystem is mounted, prove that many independent
     * file-backed descriptors no longer consume capability slots. */
    static const char *roots[] = { "/mnt", "/mnt1", "/mnt2", "/mnt3" };
    for (unsigned i = 0; i < sizeof(roots) / sizeof(roots[0]); i++) {
        char probe[64];
        int plen = make_path(probe, roots[i], "fdprobe");
        int fd = (int)sc(SYS_OPEN, (long)probe,
                         FPROC_OPEN_WRITE | FPROC_OPEN_CREATE |
                             FPROC_OPEN_TRUNC,
                         plen);
        if (fd < 0) {
            continue;
        }
        sc(SYS_CLOSE, fd, 0, 0);
        int disk_ok = disk_table_test(roots[i]);
        int elf_ok = malformed_elf_test(roots[i]);
        print(disk_ok ? "[fdtab] disk=OK\n" : "[fdtab] disk=FAIL\n");
        print(elf_ok ? "[fdtab] elf=OK\n" : "[fdtab] elf=FAIL\n");
        ok = ok && disk_ok && elf_ok;
        break;
    }

    print(ok ? "[fdtab] OK\n" : "[fdtab] FAIL\n");
    /* Once the console capability is masked off, console output must fail. */
    int masked = sc(SYS_CAP_MASK_TYPE, CAP_TYPE_CONSOLE, 0, 0) >= 0;
    int denied = sc(SYS_WRITE, (long)"x", 1, 0) < 0;
    sc(SYS_EXIT, ok && masked && denied ? 0 : 1, 0, 0);
    for (;;) {
    }
}
