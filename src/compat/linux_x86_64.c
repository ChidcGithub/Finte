/* Linux x86_64 syscall personality for ring-3 static binaries.
 *
 * T5.2 compatibility runtime module: this file is compiled only for x86_64
 * and dispatched only for FINTE_PERSONA_LINUX flows entering via the Linux
 * `syscall` instruction (64-bit ELF) or compatibility-mode int 0x80 (a.out).
 * The native Finte ABI stays unchanged. File, process and memory operations
 * below route through the capability-checked core adapters (namespace path
 * resolution, fd/file-capability tables, address-space maps); the Linux
 * syscall number translation never widens the native capability model. */
#include "finte/finte.h"
#include "finte/process.h"
#include "finte/hal.h"
#include "finte/net.h"
#include "finte/account.h"
#include "finte/compat_linux.h"
#include "finte/compat_runtime.h"

#if !defined(FINTE_ARCH_X86_64)
#error "linux_x86_64.c is an x86_64-only compatibility runtime module"
#endif

#define LX_EFAULT   14
#define LX_EINVAL   22
#define LX_EACCES   13
#define LX_ENOMEM   12
#define LX_EBADF     9
#define LX_EPERM     1
#define LX_EINTR     4
#define LX_ESRCH     3
#define LX_ERANGE   34
#define LX_ENOSYS   38
#define LX_ENOTTY   25
#define LX_EAGAIN   11
#define LX_ETIMEDOUT 110
#define LX_ENOENT    2
#define LX_EISDIR    21
#define LX_ENOTDIR   20
#define LX_ENODEV   19
#define LX_EIO       5
#define LX_ECHILD   10
#define LX_EMFILE   24
#define LX_ENOTCONN 107
#define LX_EAFNOSUPPORT 97
#define LX_EPROTONOSUPPORT 93
#define LX_EADDRINUSE 98
#define LX_EOPNOTSUPP 95
#define LX_ENOEXEC  8

#define LX_MAP_FIXED      0x10u
#define LX_MAP_ANONYMOUS  0x20u

#define LX_AT_FDCWD       (-100)
#define LX_O_WRONLY       0x1u
#define LX_O_RDWR         0x2u
#define LX_O_CREAT        0x40u
#define LX_O_TRUNC        0x200u
#define LX_O_APPEND       0x400u
#define LX_O_DIRECTORY    0x10000u

#define LX_S_IFREG        0100000u
#define LX_S_IFDIR        0040000u
#define LX_S_IFCHR        0020000u

#define LX_CLONE_VM             0x00000100u
#define LX_CLONE_FS             0x00000200u
#define LX_CLONE_FILES          0x00000400u
#define LX_CLONE_SIGHAND        0x00000800u
#define LX_CLONE_THREAD         0x00010000u
#define LX_CLONE_SYSVSEM        0x00040000u
#define LX_CLONE_SETTLS         0x00080000u
#define LX_CLONE_PARENT_SETTID  0x00100000u
#define LX_CLONE_CHILD_CLEARTID 0x00200000u
#define LX_CLONE_CHILD_SETTID   0x01000000u

#define LX_TCGETS      0x5401u
#define LX_TCSETS      0x5402u
#define LX_TIOCGWINSZ  0x5413u

#define LX_FUTEX_WAIT          0
#define LX_FUTEX_WAKE          1
#define LX_FUTEX_WAIT_BITSET   9
#define LX_FUTEX_WAKE_BITSET   10
#define LX_FUTEX_WAITERS       64

#define LX_ARCH_SET_GS 0x1001u
#define LX_ARCH_SET_FS 0x1002u
#define LX_ARCH_GET_FS 0x1003u
#define LX_ARCH_GET_GS 0x1004u

typedef struct lx_iovec {
    uint64_t base;
    uint64_t len;
} lx_iovec_t;

typedef struct lx_pollfd {
    int32_t fd;
    int16_t events;
    int16_t revents;
} lx_pollfd_t;

#define LX_POLLIN  0x0001
#define LX_POLLPRI 0x0002
#define LX_POLLOUT 0x0004
#define LX_POLLERR 0x0008
#define LX_POLLHUP 0x0010
#define LX_POLLNVAL 0x0020

typedef struct lx_timespec {
    int64_t sec;
    int64_t nsec;
} lx_timespec_t;

typedef struct lx_timeval {
    int64_t sec;
    int64_t usec;
} lx_timeval_t;

typedef struct lx_utsname {
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
    char domainname[65];
} lx_utsname_t;

typedef struct lx_rlimit {
    uint64_t cur;
    uint64_t max;
} lx_rlimit_t;

/* x86_64 struct stat layout. */
typedef struct lx_stat {
    uint64_t dev;
    uint64_t ino;
    uint64_t nlink;
    uint32_t mode;
    uint32_t uid;
    uint32_t gid;
    uint32_t pad0;
    uint64_t rdev;
    uint64_t size;
    uint64_t blksize;
    uint64_t blocks;
    int64_t atime_sec;
    int64_t atime_nsec;
    int64_t mtime_sec;
    int64_t mtime_nsec;
    int64_t ctime_sec;
    int64_t ctime_nsec;
    int64_t unused[3];
} lx_stat_t;

static int64_t lx_err(int err)
{
    return -(int64_t)err;
}

static fflow_t *lx_flow(void)
{
    return finte_flow_current();
}

static int lx_copy_in(fflow_t *f, void *dst, uint64_t uva, size_t len)
{
    return finte_user_copy_in(f, dst, uva, len);
}

static int lx_copy_out(fflow_t *f, uint64_t uva, const void *src, size_t len)
{
    return finte_user_copy_out(f, uva, src, len);
}

static int lx_copy_path(fflow_t *f, char *dst, size_t cap, uint64_t uva)
{
    if (!dst || cap < 2) {
        return -LX_EINVAL;
    }
    for (size_t i = 0; i + 1 < cap; i++) {
        if (lx_copy_in(f, &dst[i], uva + i, 1) != 0) {
            return -LX_EFAULT;
        }
        if (dst[i] == 0) {
            return 0;
        }
    }
    dst[cap - 1] = 0;
    return -LX_ERANGE;
}

static int lx_perm_check(fproc_t *p, const fdfs_stat_t *st, uint32_t access);

static int64_t lx_openat(fflow_t *f, fproc_t *p, uint64_t dirfd,
                         uint64_t path_uva, uint64_t flags)
{
    char path[FDISK_PATH_MAX];
    if (!p) {
        return lx_err(LX_EBADF);
    }
    int rc = lx_copy_path(f, path, sizeof(path), path_uva);
    if (rc != 0) {
        return rc;
    }
    if (!path[0]) {
        return lx_err(LX_ENOENT);
    }
    if (path[0] != '/' && (int32_t)dirfd != LX_AT_FDCWD) {
        return lx_err(LX_ENOTDIR);
    }
    if (flags & LX_O_DIRECTORY) {
        return lx_err(LX_EISDIR);
    }
    char full[FDISK_PATH_MAX];
    if (path[0] != '/') {
        full[0] = '/';
        finte_strlcpy(full + 1, path, sizeof(full) - 1);
    } else {
        finte_strlcpy(full, path, sizeof(full));
    }
    fdfs_stat_t info;
    if (finte_proc_path_stat(p, full, &info) == 0) {
        if (info.mode == FDISK_MODE_DIR) {
            return lx_err(LX_EISDIR);
        }
        uint32_t access = (uint32_t)flags & 3u;
        if (flags & LX_O_TRUNC) {
            access = 1; /* requires write permission */
        }
        rc = lx_perm_check(p, &info, access);
        if (rc != 0) {
            return rc;
        }
    } else if (!(flags & LX_O_CREAT)) {
        return lx_err(LX_ENOENT);
    } else if (!finte_path_fs_bound(p->flow) &&
               finte_account_check_create_as(p->euid, p->egid, full, 0) !=
                   0) {
        return lx_err(LX_EACCES);
    }
    uint32_t fflags = 0;
    uint32_t access_linux = (uint32_t)flags & 3u;
    if (access_linux == 0 || access_linux == 2) {
        fflags |= FPROC_OPEN_READ;
    }
    if (access_linux == 1 || access_linux == 2) {
        fflags |= FPROC_OPEN_WRITE;
    }
    if (flags & LX_O_CREAT) {
        fflags |= FPROC_OPEN_CREATE;
    }
    if (flags & LX_O_TRUNC) {
        fflags |= FPROC_OPEN_TRUNC;
    }
    int fd = finte_proc_fd_open(p, full, fflags);
    if (fd < 0) {
        return lx_err(LX_ENOENT);
    }
    return fd;
}

static void lx_fill_stat(lx_stat_t *st, uint64_t size, uint32_t type,
                         uint32_t perm, uint32_t uid, uint32_t gid,
                         uint64_t mtime)
{
    finte_memset(st, 0, sizeof(*st));
    st->dev = 1;
    st->ino = 1;
    st->nlink = 1;
    st->mode = type | (perm & 07777u);
    st->uid = uid;
    st->gid = gid;
    st->size = size;
    st->blksize = 4096;
    st->blocks = (size + 511u) / 512u;
    st->atime_sec = (int64_t)mtime;
    st->mtime_sec = (int64_t)mtime;
    st->ctime_sec = (int64_t)mtime;
}

static int lx_perm_check(fproc_t *p, const fdfs_stat_t *st, uint32_t access)
{
    if (!p || !st) {
        return -LX_EINVAL;
    }
    if (p->euid == 0) {
        return 0; /* root bypasses the permission bits */
    }
    uint32_t need = 0;
    if ((access & 3u) == 0 || (access & 3u) == 2) {
        need |= 4; /* read */
    }
    if ((access & 3u) == 1 || (access & 3u) == 2) {
        need |= 2; /* write */
    }
    uint32_t perm = st->perm ? st->perm : 0644u;
    uint32_t bits;
    if (p->euid == st->uid) {
        bits = (perm >> 6) & 7u;
    } else if (p->egid == st->gid) {
        bits = (perm >> 3) & 7u;
    } else {
        bits = perm & 7u;
    }
    return (bits & need) == need ? 0 : -LX_EACCES;
}

static int lx_fd_valid(fproc_t *p, uint64_t fd)
{
    return p && fd <= 0x7FFFFFFFull && finte_proc_fd_valid(p, fd);
}

static int64_t lx_stat_fd(fflow_t *f, fproc_t *p, uint64_t fd, uint64_t uva)
{
    fdfs_stat_t info;
    if (!lx_fd_valid(p, fd) || finte_proc_fd_stat(p, (int)fd, &info) != 0) {
        return lx_err(LX_EBADF);
    }
    lx_stat_t st;
    uint32_t type = fd <= 2 ? LX_S_IFCHR : LX_S_IFREG;
    uint32_t perm = fd <= 2 ? 0620u : info.perm;
    lx_fill_stat(&st, info.size, type, perm, info.uid, info.gid,
                 info.mtime);
    if (lx_copy_out(f, uva, &st, sizeof(st)) != 0) {
        return lx_err(LX_EFAULT);
    }
    return 0;
}

static int64_t lx_stat_path(fflow_t *f, fproc_t *p, uint64_t path_uva,
                            uint64_t st_uva)
{
    char path[FDISK_PATH_MAX];
    int rc = lx_copy_path(f, path, sizeof(path), path_uva);
    if (rc != 0) {
        return rc;
    }
    char full[FDISK_PATH_MAX];
    if (path[0] != '/') {
        full[0] = '/';
        finte_strlcpy(full + 1, path, sizeof(full) - 1);
    } else {
        finte_strlcpy(full, path, sizeof(full));
    }
    fdfs_stat_t info;
    if (finte_proc_path_stat(p, full, &info) != 0) {
        return lx_err(LX_ENOENT);
    }
    lx_stat_t st;
    uint32_t type = info.mode == FDISK_MODE_DIR ? LX_S_IFDIR : LX_S_IFREG;
    uint32_t perm = info.perm ? info.perm
                              : (type == LX_S_IFDIR ? 0755u : 0644u);
    lx_fill_stat(&st, info.size, type, perm, info.uid, info.gid, info.mtime);
    if (lx_copy_out(f, st_uva, &st, sizeof(st)) != 0) {
        return lx_err(LX_EFAULT);
    }
    return 0;
}

static int64_t lx_write(fflow_t *f, fproc_t *p, uint64_t fd, uint64_t uva,
                        uint64_t len)
{
    if (!p || len > (1024u * 1024u)) {
        return lx_err(LX_EINVAL);
    }
    if (!finte_proc_fd_valid(p, fd)) {
        return lx_err(LX_EBADF);
    }
    if (finte_user_range_ok(f, uva, len, 0) != 0) {
        return lx_err(LX_EFAULT);
    }
    int n = finte_proc_fd_write(p, fd, uva, len);
    return n < 0 ? lx_err(LX_EBADF) : n;
}

static int64_t lx_read(fflow_t *f, fproc_t *p, uint64_t fd, uint64_t uva,
                       uint64_t len)
{
    if (!p || len > (1024u * 1024u)) {
        return lx_err(LX_EINVAL);
    }
    if (!finte_proc_fd_valid(p, fd)) {
        return lx_err(LX_EBADF);
    }
    if (finte_user_range_ok(f, uva, len, 1) != 0) {
        return lx_err(LX_EFAULT);
    }
    int n = finte_proc_fd_read(p, fd, uva, len);
    return n < 0 ? lx_err(LX_EBADF) : n;
}

static int64_t lx_readv(fflow_t *f, fproc_t *p, const uint64_t args[6])
{
    uint64_t fd = args[0];
    uint64_t iov_uva = args[1];
    uint64_t count = args[2];
    if (!p || count > 1024u) {
        return lx_err(LX_EINVAL);
    }
    if (!finte_proc_fd_valid(p, fd)) {
        return lx_err(LX_EBADF);
    }
    uint64_t total = 0;
    for (uint64_t i = 0; i < count; i++) {
        lx_iovec_t iov;
        if (i > ((~(uint64_t)0) - iov_uva) / sizeof(iov) ||
            lx_copy_in(f, &iov, iov_uva + i * sizeof(iov), sizeof(iov)) != 0) {
            return total ? (int64_t)total : lx_err(LX_EFAULT);
        }
        if (iov.len == 0) {
            continue;
        }
        if (finte_user_range_ok(f, iov.base, iov.len, 1) != 0) {
            return total ? (int64_t)total : lx_err(LX_EFAULT);
        }
        int n = finte_proc_fd_read(p, fd, iov.base, iov.len);
        if (n < 0) {
            return total ? (int64_t)total : lx_err(LX_EBADF);
        }
        total += (uint64_t)n;
        if ((uint64_t)n < iov.len) {
            break;
        }
    }
    return (int64_t)total;
}

static int64_t lx_pread(fflow_t *f, fproc_t *p, const uint64_t args[6])
{
    if (!p) {
        return lx_err(LX_EINVAL);
    }
    if ((int64_t)args[3] < 0) {
        return lx_err(LX_EINVAL);
    }
    if (!finte_proc_fd_valid(p, args[0])) {
        return lx_err(LX_EBADF);
    }
    if (finte_user_range_ok(f, args[1], args[2], 1) != 0) {
        return lx_err(LX_EFAULT);
    }
    int n = finte_proc_fd_pread(p, (int)args[0], args[3], args[1], args[2]);
    return n < 0 ? lx_err(LX_EBADF) : n;
}

static int64_t lx_pwrite(fflow_t *f, fproc_t *p, const uint64_t args[6])
{
    if (!p) {
        return lx_err(LX_EINVAL);
    }
    if ((int64_t)args[3] < 0) {
        return lx_err(LX_EINVAL);
    }
    if (!finte_proc_fd_valid(p, args[0])) {
        return lx_err(LX_EBADF);
    }
    if (finte_user_range_ok(f, args[1], args[2], 0) != 0) {
        return lx_err(LX_EFAULT);
    }
    int n = finte_proc_fd_pwrite(p, (int)args[0], args[3], args[1], args[2]);
    return n < 0 ? lx_err(LX_EBADF) : n;
}

static int64_t lx_writev(fflow_t *f, fproc_t *p, const uint64_t args[6])
{
    uint64_t fd = args[0];
    uint64_t iov_uva = args[1];
    uint64_t count = args[2];
    if (!p || count > 1024u) {
        return lx_err(LX_EINVAL);
    }
    if (!finte_proc_fd_valid(p, fd)) {
        return lx_err(LX_EBADF);
    }
    uint64_t total = 0;
    for (uint64_t i = 0; i < count; i++) {
        lx_iovec_t iov;
        if (i > ((~(uint64_t)0) - iov_uva) / sizeof(iov) ||
            lx_copy_in(f, &iov, iov_uva + i * sizeof(iov), sizeof(iov)) != 0) {
            return total ? (int64_t)total : lx_err(LX_EFAULT);
        }
        if (iov.len == 0) {
            continue;
        }
        if (finte_user_range_ok(f, iov.base, iov.len, 0) != 0) {
            return total ? (int64_t)total : lx_err(LX_EFAULT);
        }
        int n = finte_proc_fd_write(p, fd, iov.base, iov.len);
        if (n < 0) {
            return total ? (int64_t)total : lx_err(LX_EBADF);
        }
        total += (uint64_t)n;
        if ((uint64_t)n < iov.len) {
            break;
        }
    }
    return (int64_t)total;
}

static int64_t lx_net_err(int rc)
{
    if (rc >= 0) {
        return rc;
    }
    if (rc == FINTE_ERR_AGAIN) {
        return lx_err(LX_EAGAIN);
    }
    if (rc == FINTE_ERR_BUSY) {
        return lx_err(LX_EADDRINUSE);
    }
    if (rc == FINTE_ERR_NOENT) {
        return lx_err(LX_ENOENT);
    }
    if (rc == FINTE_ERR_INVAL) {
        return lx_err(LX_EINVAL);
    }
    if (rc == FINTE_ERR_LIMIT) {
        return lx_err(LX_EMFILE);
    }
    return lx_err(LX_EIO);
}

static int64_t lx_socket(fproc_t *p, const uint64_t args[6])
{
    if (args[0] != 2 && args[0] != 10) { /* AF_INET / AF_INET6 */
        return lx_err(LX_EAFNOSUPPORT);
    }
    int base = (int)args[1] & 0xF;
    if (base != 1 && base != 2) {
        return lx_err(LX_EPROTONOSUPPORT);
    }
    return lx_net_err(finte_proc_socket(p, (int)args[0], (int)args[1],
                                        (int)args[2]));
}

static int64_t lx_connect(fproc_t *p, const uint64_t args[6])
{
    return lx_net_err(finte_proc_socket_connect(p, (int)args[0], args[1],
                                                args[2]));
}

static int64_t lx_bind(fproc_t *p, const uint64_t args[6])
{
    return lx_net_err(finte_proc_socket_bind(p, (int)args[0], args[1],
                                             args[2]));
}

static int64_t lx_listen(fproc_t *p, const uint64_t args[6])
{
    return lx_net_err(finte_proc_socket_listen(p, (int)args[0],
                                               (int)args[1]));
}

static int64_t lx_accept4(fproc_t *p, const uint64_t args[6], int flags)
{
    return lx_net_err(finte_proc_socket_accept(p, (int)args[0], args[1],
                                               args[2], flags));
}

static int64_t lx_sendto(fproc_t *p, const uint64_t args[6])
{
    return lx_net_err(finte_proc_socket_sendto(
        p, (int)args[0], args[1], args[2], args[3], args[4], args[5]));
}

static int64_t lx_recvfrom(fproc_t *p, const uint64_t args[6])
{
    return lx_net_err(finte_proc_socket_recvfrom(
        p, (int)args[0], args[1], args[2], args[3], args[4], args[5]));
}

static int64_t lx_recvmsg(fproc_t *p, const uint64_t args[6])
{
    return lx_net_err(finte_proc_socket_recvmsg(p, (int)args[0], args[1],
                                                args[2]));
}

static int64_t lx_poll(fflow_t *f, fproc_t *p, uint64_t fds_uva,
                       uint64_t nfds, int timeout_ms)
{
    if (!p || nfds > 64) {
        return lx_err(LX_EINVAL);
    }
    if (nfds == 0) {
        return 0;
    }
    lx_pollfd_t fds[64];
    if (lx_copy_in(f, fds, fds_uva, (size_t)nfds * sizeof(lx_pollfd_t)) != 0) {
        return lx_err(LX_EFAULT);
    }
    uint64_t start = hal_now_ns();
    uint64_t limit = timeout_ms < 0 ? 30000u : (uint64_t)timeout_ms;
    for (;;) {
        int ready = 0;
        for (uint64_t i = 0; i < nfds; i++) {
            short rev = 0;
            int fd = fds[i].fd;
            if (fd >= 0) {
                int rd = finte_proc_socket_readable(p, fd);
                if ((fds[i].events & (LX_POLLIN | LX_POLLPRI)) &&
                    (rd < 0 || rd > 0)) {
                    rev |= LX_POLLIN;
                }
                if (fds[i].events & LX_POLLOUT) {
                    rev |= LX_POLLOUT;
                }
            }
            fds[i].revents = rev;
            if (rev) {
                ready++;
            }
        }
        if (ready || timeout_ms == 0 ||
            (hal_now_ns() - start) / 1000000ull >= limit) {
            if (lx_copy_out(f, fds_uva, fds,
                            (size_t)nfds * sizeof(lx_pollfd_t)) != 0) {
                return lx_err(LX_EFAULT);
            }
            return ready;
        }
        finte_net_poll();
        finte_flow_yield(f);
    }
}

static int64_t lx_ppoll(fflow_t *f, fproc_t *p, const uint64_t args[6])
{
    int timeout = -1;
    if (args[2]) {
        lx_timespec_t ts;
        if (lx_copy_in(f, &ts, args[2], sizeof(ts)) != 0) {
            return lx_err(LX_EFAULT);
        }
        if (ts.sec < 0 || ts.nsec < 0) {
            return lx_err(LX_EINVAL);
        }
        uint64_t ms = (uint64_t)ts.sec * 1000u +
                      (uint64_t)ts.nsec / 1000000u;
        timeout = ms > 0x7FFFFFFFu ? 0x7FFFFFFF : (int)ms;
    }
    return lx_poll(f, p, args[0], args[1], timeout);
}

static int64_t lx_brk(fproc_t *p, uint64_t requested)
{
    if (!p || !p->space) {
        return lx_err(LX_ENOMEM);
    }
    if (requested == 0) {
        return (int64_t)p->linux_brk;
    }
    if (requested < FPROC_LINUX_BRK_BASE ||
        requested > p->linux_brk_limit) {
        return (int64_t)p->linux_brk;
    }
    uint64_t old_end = p->linux_brk_end;
    if (requested > old_end) {
        uint64_t start = (old_end + 0xFFFu) & ~0xFFFull;
        uint64_t end = (requested + 0xFFFu) & ~0xFFFull;
        for (uint64_t va = start; va < end; va += 4096u) {
            if (finte_as_translate(p->space, va, 0) != 0) {
                continue;
            }
            void *page = finte_as_alloc_page(p->space);
            if (!page) {
                return (int64_t)p->linux_brk;
            }
            if (finte_as_map(p->space, va, (uint64_t)(uintptr_t)page,
                             FPROC_PROT_READ | FPROC_PROT_WRITE) != 0) {
                finte_as_free_page(p->space, page);
                return (int64_t)p->linux_brk;
            }
        }
        p->linux_brk_end = end;
    } else if (requested < old_end) {
        uint64_t end = (requested + 0xFFFu) & ~0xFFFull;
        for (uint64_t va = end; va < old_end; va += 4096u) {
            uint64_t pa = 0;
            if (finte_as_unmap(p->space, va, &pa) == 0 && pa) {
                finte_as_free_page(p->space, (void *)(uintptr_t)pa);
            }
        }
        p->linux_brk_end = end;
    }
    p->linux_brk = requested;
    return (int64_t)requested;
}

static int64_t lx_mmap(fflow_t *f, fproc_t *p, const uint64_t args[6])
{
    (void)f;
    uint64_t addr = args[0];
    uint64_t len = args[1];
    uint64_t prot = args[2];
    uint64_t flags = args[3];
    if (!p || len == 0) {
        return lx_err(LX_EINVAL);
    }
    uint32_t fprot = (uint32_t)prot & 7u;
    if (fprot == 0) {
        fprot = FPROC_PROT_READ;
    }
    if ((flags & LX_MAP_ANONYMOUS) == 0) {
        uint64_t fd = args[4];
        uint64_t offset = args[5];
        if ((int64_t)fd < 0 || (offset & 0xFFFull) != 0) {
            return lx_err(LX_EBADF);
        }
        int fixed = (flags & LX_MAP_FIXED) != 0;
        uint64_t want = fixed ? (addr & ~0xFFFull) : 0;
        uint64_t va = finte_proc_mmap_file_at(p, fd, len, fprot, offset, want,
                                              fixed);
        return va == 0 ? lx_err(LX_ENOMEM) : (int64_t)va;
    }
    uint64_t fixed = (flags & LX_MAP_FIXED) ? (addr & ~0xFFFull) : 0;
    uint64_t va = finte_proc_mmap_anon(p, fixed, len, fprot);
    return va == 0 ? lx_err(LX_ENOMEM) : (int64_t)va;
}

static int64_t lx_mprotect(fflow_t *f, fproc_t *p, const uint64_t args[6])
{
    (void)f;
    uint64_t addr = args[0];
    uint64_t len = args[1];
    uint32_t prot = (uint32_t)args[2] & 7u;
    if (!p || len == 0) {
        return lx_err(LX_EINVAL);
    }
    uint64_t start = addr & ~0xFFFull;
    uint64_t end = (addr + len + 0xFFFu) & ~0xFFFull;
    if (end < start) {
        return lx_err(LX_EINVAL);
    }
    for (int i = 0; i < FPROC_MAX_MAPS; i++) {
        fmap_t *m = &p->maps[i];
        if (!m->used || m->va >= end || m->va + m->len <= start) {
            continue;
        }
        m->prot = (uint8_t)prot;
    }
    for (uint64_t va = start; va < end; va += 4096u) {
        uint64_t pa = finte_as_translate(p->space, va, 0);
        if (pa) {
            (void)finte_as_map(p->space, va, pa & ~0xFFFull, prot);
        }
    }
    finte_as_flush(p->space);
    return 0;
}

static int64_t lx_getrandom(fflow_t *f, const uint64_t args[6])
{
    uint64_t uva = args[0];
    uint64_t len = args[1];
    uint8_t buf[256];
    while (len) {
        size_t chunk = len > sizeof(buf) ? sizeof(buf) : (size_t)len;
        for (size_t i = 0; i < chunk; i++) {
            finte_core.rng ^= finte_core.rng << 13;
            finte_core.rng ^= finte_core.rng >> 17;
            finte_core.rng ^= finte_core.rng << 5;
            buf[i] = (uint8_t)(finte_core.rng >> 24);
        }
        if (lx_copy_out(f, uva, buf, chunk) != 0) {
            return lx_err(LX_EFAULT);
        }
        uva += chunk;
        len -= chunk;
    }
    return (int64_t)args[1];
}

static int64_t lx_gettimeofday(fflow_t *f, const uint64_t args[6])
{
    uint64_t ns = hal_now_ns();
    lx_timeval_t tv;
    tv.sec = (int64_t)(ns / 1000000000ull);
    tv.usec = (int64_t)((ns % 1000000000ull) / 1000ull);
    if (args[0] && lx_copy_out(f, args[0], &tv, sizeof(tv)) != 0) {
        return lx_err(LX_EFAULT);
    }
    if (args[1]) {
        uint32_t tz[2] = { 0, 0 };
        if (lx_copy_out(f, args[1], tz, sizeof(tz)) != 0) {
            return lx_err(LX_EFAULT);
        }
    }
    return 0;
}

static int64_t lx_clock_gettime(fflow_t *f, const uint64_t args[6])
{
    uint64_t clk = args[0];
    uint64_t ns = hal_now_ns();
    lx_timespec_t ts;
    switch (clk) {
    case 0: /* CLOCK_REALTIME */
    case 1: /* CLOCK_MONOTONIC */
    case 4: /* CLOCK_MONOTONIC_RAW */
    case 7: /* CLOCK_BOOTTIME */
        ts.sec = (int64_t)(ns / 1000000000ull);
        ts.nsec = (int64_t)(ns % 1000000000ull);
        break;
    case 2: /* CLOCK_PROCESS_CPUTIME_ID */
    case 3: /* CLOCK_THREAD_CPUTIME_ID */
        ts.sec = 0;
        ts.nsec = 0;
        break;
    default:
        return lx_err(LX_EINVAL);
    }
    if (lx_copy_out(f, args[1], &ts, sizeof(ts)) != 0) {
        return lx_err(LX_EFAULT);
    }
    return 0;
}

static int64_t lx_clock_getres(fflow_t *f, const uint64_t args[6])
{
    switch (args[0]) {
    case 0: /* CLOCK_REALTIME */
    case 1: /* CLOCK_MONOTONIC */
    case 2: /* CLOCK_PROCESS_CPUTIME_ID */
    case 3: /* CLOCK_THREAD_CPUTIME_ID */
    case 4: /* CLOCK_MONOTONIC_RAW */
    case 7: /* CLOCK_BOOTTIME */
        break;
    default:
        return lx_err(LX_EINVAL);
    }
    lx_timespec_t ts = {0, 1};
    if (args[1] && lx_copy_out(f, args[1], &ts, sizeof(ts)) != 0) {
        return lx_err(LX_EFAULT);
    }
    return 0;
}

static int64_t lx_ioctl(fflow_t *f, fproc_t *p, const uint64_t args[6])
{
    if (!lx_fd_valid(p, args[0])) {
        return lx_err(LX_EBADF);
    }
    uint64_t request = args[1];
    if (request == LX_TCGETS) {
        uint8_t termios[64];
        finte_memset(termios, 0, sizeof(termios));
        if (args[2] && lx_copy_out(f, args[2], termios, sizeof(termios)) != 0) {
            return lx_err(LX_EFAULT);
        }
        return 0;
    }
    if (request == LX_TCSETS) {
        return 0;
    }
    if (request == LX_TIOCGWINSZ) {
        uint16_t ws[4] = {25, 80, 0, 0};
        if (args[2] && lx_copy_out(f, args[2], ws, sizeof(ws)) != 0) {
            return lx_err(LX_EFAULT);
        }
        return 0;
    }
    return lx_err(LX_ENOTTY);
}

static int64_t lx_uname(fflow_t *f, const uint64_t args[6])
{
    lx_utsname_t u;
    finte_memset(&u, 0, sizeof(u));
    finte_strlcpy(u.sysname, "Linux", sizeof(u.sysname));
    finte_strlcpy(u.nodename, "finte", sizeof(u.nodename));
    finte_strlcpy(u.release, "6.1.0-finte", sizeof(u.release));
    finte_strlcpy(u.version, "#1", sizeof(u.version));
#if defined(__aarch64__)
    finte_strlcpy(u.machine, "aarch64", sizeof(u.machine));
#else
    finte_strlcpy(u.machine, "x86_64", sizeof(u.machine));
#endif
    finte_strlcpy(u.domainname, "(none)", sizeof(u.domainname));
    if (lx_copy_out(f, args[0], &u, sizeof(u)) != 0) {
        return lx_err(LX_EFAULT);
    }
    return 0;
}

static int64_t lx_arch_prctl(fflow_t *f, fproc_t *p, const uint64_t args[6])
{
    (void)p;
    uint64_t code = args[0];
    uint64_t addr = args[1];
    if (code == LX_ARCH_SET_FS) {
        hal_user_set_fs(addr);
        fthread_t *t = finte_proc_current_thread(f);
        if (t) {
            t->initial_fs_base = addr;
            if (t->ctx) {
                t->ctx->fs_base = addr;
            }
        }
        return 0;
    }
    if (code == LX_ARCH_GET_FS) {
        uint64_t base = hal_user_get_fs();
        if (lx_copy_out(f, addr, &base, sizeof(base)) != 0) {
            return lx_err(LX_EFAULT);
        }
        return 0;
    }
    if (code == LX_ARCH_SET_GS || code == LX_ARCH_GET_GS) {
        return lx_err(LX_EINVAL); /* the kernel owns GS for per-CPU state */
    }
    return lx_err(LX_EINVAL);
}

typedef struct lx_futex_waiter {
    int used;
    int woken;
    fproc_t *proc;
    fthread_t *thread;
    uint64_t uaddr;
    struct lx_futex_waiter *next;
} lx_futex_waiter_t;

static lx_futex_waiter_t g_lx_futex_waiters[LX_FUTEX_WAITERS];
static lx_futex_waiter_t *g_lx_futex_head;

static void lx_futex_remove_locked(lx_futex_waiter_t *w);
static void lx_futex_free_locked(lx_futex_waiter_t *w);

/* All waiter-list operations run under the global core lock. A FUTEX_WAKE
 * removes matching entries and marks them woken; the waiting thread owns
 * and releases its own pool slot after it resumes. max < 0 wakes all. */
static int lx_futex_wake_locked(fproc_t *p, uint64_t uaddr, int max)
{
    int woken = 0;
    lx_futex_waiter_t **pp = &g_lx_futex_head;
    while (*pp && (max < 0 || woken < max)) {
        lx_futex_waiter_t *w = *pp;
        if (w->proc == p && w->uaddr == uaddr) {
            *pp = w->next;
            w->next = NULL;
            w->woken = 1;
            if (w->thread) {
                finte_sched_wake_thread(w->thread);
            }
            woken++;
        } else {
            pp = &w->next;
        }
    }
    return woken;
}

/* Linux CLONE_CHILD_CLEARTID also wakes FUTEX_WAIT waiters on the cleared
 * word (musl uses this for pthread_join). Called with a Thread dying, so
 * wake every matching waiter. */
void finte_linux_futex_wake_addr(fproc_t *p, uint64_t uaddr)
{
    if (!p || !uaddr) {
        return;
    }
    finte_core_lock();
    (void)lx_futex_wake_locked(p, uaddr, -1);
    finte_core_unlock();
}

/* Drop waiters owned by a released Thread so stale Thread slots can never be
 * woken if a Flow is terminated while a Thread was blocked in FUTEX_WAIT. */
void finte_linux_futex_reap_thread(fthread_t *t)
{
    if (!t) {
        return;
    }
    finte_core_lock();
    lx_futex_waiter_t **pp = &g_lx_futex_head;
    while (*pp) {
        lx_futex_waiter_t *w = *pp;
        if (w->thread == t) {
            *pp = w->next;
            lx_futex_free_locked(w);
        } else {
            pp = &w->next;
        }
    }
    finte_core_unlock();
}

static void lx_futex_remove_locked(lx_futex_waiter_t *w)
{
    lx_futex_waiter_t **pp = &g_lx_futex_head;
    while (*pp) {
        if (*pp == w) {
            *pp = w->next;
            w->next = NULL;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void lx_futex_free_locked(lx_futex_waiter_t *w)
{
    w->used = 0;
    w->woken = 0;
    w->proc = NULL;
    w->thread = NULL;
    w->uaddr = 0;
    w->next = NULL;
}

static lx_futex_waiter_t *lx_futex_alloc_locked(fproc_t *p,
                                                uint64_t uaddr,
                                                fthread_t *t)
{
    for (uint32_t i = 0; i < LX_FUTEX_WAITERS; i++) {
        lx_futex_waiter_t *w = &g_lx_futex_waiters[i];
        if (w->used) {
            continue;
        }
        w->used = 1;
        w->woken = 0;
        w->proc = p;
        w->thread = t;
        w->uaddr = uaddr;
        w->next = g_lx_futex_head;
        g_lx_futex_head = w;
        return w;
    }
    return NULL;
}

static void lx_futex_discard(lx_futex_waiter_t *w)
{
    finte_core_lock();
    lx_futex_remove_locked(w);
    lx_futex_free_locked(w);
    finte_core_unlock();
}

static int lx_futex_timeout(fflow_t *f, uint64_t op, uint64_t uva,
                            uint64_t *out_ns)
{
    *out_ns = 0;
    if (uva == 0) {
        return 0;
    }
    lx_timespec_t ts;
    if (lx_copy_in(f, &ts, uva, sizeof(ts)) != 0) {
        return -LX_EFAULT;
    }
    if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000) {
        return -LX_EINVAL;
    }
    if ((uint64_t)ts.sec > UINT64_MAX / 1000000000ull) {
        return -LX_EINVAL;
    }
    uint64_t ns = (uint64_t)ts.sec * 1000000000ull + (uint64_t)ts.nsec;
    if (op == LX_FUTEX_WAIT_BITSET) {
        uint64_t now = hal_now_ns();
        ns = ns > now ? ns - now : 0;
    }
    if (ns == 0) {
        ns = 1; /* a zero/expired timeout returns ETIMEDOUT promptly */
    }
    *out_ns = ns;
    return 0;
}

static int64_t lx_futex_wait(fflow_t *f, fproc_t *p, uint64_t uaddr,
                             uint32_t expected, uint64_t op,
                             uint64_t timeout_uva)
{
    uint32_t value = 0;
    if (lx_copy_in(f, &value, uaddr, sizeof(value)) != 0) {
        return lx_err(LX_EFAULT);
    }
    if (value != expected) {
        return lx_err(LX_EAGAIN);
    }
    uint64_t timeout_ns = 0;
    int trc = lx_futex_timeout(f, op, timeout_uva, &timeout_ns);
    if (trc != 0) {
        return trc;
    }
    fthread_t *t = finte_proc_current_thread(f);
    if (!p || !t || !t->ctx || !hal_cpu_self()->sched_ctx) {
        return lx_err(LX_EINVAL);
    }

    finte_core_lock();
    lx_futex_waiter_t *w = lx_futex_alloc_locked(p, uaddr, t);
    finte_core_unlock();
    if (!w) {
        return lx_err(LX_ENOMEM);
    }

    /* Recheck after publishing the waiter: a waker that ran between the
     * first check and registration either sees this waiter or has already
     * changed the value. */
    if (lx_copy_in(f, &value, uaddr, sizeof(value)) != 0) {
        lx_futex_discard(w);
        return lx_err(LX_EFAULT);
    }
    if (value != expected) {
        lx_futex_discard(w);
        return 0;
    }

    finte_core_lock();
    if (w->woken) {
        finte_core_unlock();
        lx_futex_discard(w);
        return 0;
    }
    finte_core_unlock();

    uint64_t deadline = 0;
    if (timeout_ns) {
        deadline = hal_now_ns() + timeout_ns;
        if (deadline < timeout_ns) {
            deadline = UINT64_MAX;
        }
    }
    int64_t result = 0;
    for (;;) {
        finte_core_lock();
        if (w->woken) {
            finte_core_unlock();
            result = 0;
            break;
        }
        if (deadline && hal_now_ns() >= deadline) {
            lx_futex_remove_locked(w);
            finte_core_unlock();
            result = lx_err(LX_ETIMEDOUT);
            break;
        }
        t->blocking = 1;
        if (deadline) {
            finte_sched_sleep_thread(t, deadline);
        }
        uint32_t depth = finte_core_lock_suspend();
        hal_ctx_switch(t->ctx, hal_cpu_self()->sched_ctx);
        finte_core_lock_resume(depth);
        t->blocking = 0;
        t->wake_pending = 0;
        f->state = FINTE_FLOW_RUNNING;
        t->state = FINTE_THREAD_RUNNING;

        if (w->woken) {
            finte_core_unlock();
            result = 0;
            break;
        }
        if (f->abort ||
            (p && (p->killed || finte_proc_signal_pending(p)))) {
            lx_futex_remove_locked(w);
            finte_core_unlock();
            result = lx_err(LX_EINTR);
            break;
        }
        if (deadline && hal_now_ns() >= deadline) {
            lx_futex_remove_locked(w);
            finte_core_unlock();
            result = lx_err(LX_ETIMEDOUT);
            break;
        }
        finte_core_unlock();

        /* Spurious wake: the word may have changed without FUTEX_WAKE. */
        if (lx_copy_in(f, &value, uaddr, sizeof(value)) != 0) {
            lx_futex_discard(w);
            return lx_err(LX_EFAULT);
        }
        if (value != expected) {
            lx_futex_discard(w);
            return 0;
        }
    }
    finte_core_lock();
    lx_futex_remove_locked(w);
    lx_futex_free_locked(w);
    finte_core_unlock();
    return result;
}

static int64_t lx_futex(fflow_t *f, fproc_t *p, const uint64_t args[6])
{
    uint64_t uaddr = args[0];
    uint64_t op = args[1] & 0x7Fu;
    if (!uaddr || (uaddr & 3u) != 0) {
        return lx_err(LX_EINVAL);
    }
    if (op == LX_FUTEX_WAIT || op == LX_FUTEX_WAIT_BITSET) {
        return lx_futex_wait(f, p, uaddr, (uint32_t)args[2], op, args[3]);
    }
    if (op == LX_FUTEX_WAKE || op == LX_FUTEX_WAKE_BITSET) {
        int count = (int)(uint32_t)args[2];
        if (count <= 0) {
            return 0;
        }
        finte_core_lock();
        int woken = lx_futex_wake_locked(p, uaddr, count);
        finte_core_unlock();
        return woken;
    }
    return 0;
}

static int64_t lx_clone(fflow_t *f, fproc_t *p, const uint64_t args[6],
                        void *frame)
{
    (void)f;
    if ((args[0] & 0x100u) == 0) {
        return (int64_t)finte_proc_linux_fork(
            p, (const uint64_t *)frame);
    }
    uint64_t tid = finte_proc_linux_clone(p, (const uint64_t *)frame, args[0],
                                          args[1], args[2], args[3], args[4]);
    return (int64_t)tid;
}

typedef struct lx_ksigaction {
    uint64_t handler;
    uint64_t flags;
    uint64_t restorer;
    uint64_t mask;
} lx_ksigaction_t;

static uint32_t lx_mask_in(uint64_t lx)
{
    return (uint32_t)(lx << 1);
}

static uint64_t lx_mask_out(uint32_t kernel)
{
    return (uint64_t)(kernel >> 1);
}

static int64_t lx_sigaction(fflow_t *f, fproc_t *p, const uint64_t args[6])
{
    uint32_t sig = (uint32_t)args[0];
    if (!p || sig == 0 || sig >= 65 || args[3] != 8) {
        return lx_err(LX_EINVAL);
    }
    lx_ksigaction_t old;
    if (args[2]) {
        old.handler = p->sigs[sig].handler;
        old.flags = p->sigs[sig].flags;
        old.restorer = p->sigs[sig].restorer;
        old.mask = lx_mask_out((uint32_t)p->sigs[sig].mask);
        if (lx_copy_out(f, args[2], &old, sizeof(old)) != 0) {
            return lx_err(LX_EFAULT);
        }
    }
    if (args[1]) {
        lx_ksigaction_t act;
        if (lx_copy_in(f, &act, args[1], sizeof(act)) != 0) {
            return lx_err(LX_EFAULT);
        }
        if (act.handler > 1 && act.handler >= FPROC_USER_LIMIT) {
            return lx_err(LX_EFAULT);
        }
        p->sigs[sig].handler = act.handler;
        p->sigs[sig].restorer = act.restorer;
        p->sigs[sig].flags = (uint32_t)act.flags;
        p->sigs[sig].mask = lx_mask_in(act.mask);
        p->sigs[sig].pending = 0;
    }
    return 0;
}

static int64_t lx_sigprocmask(fflow_t *f, fproc_t *p,
                              const uint64_t args[6])
{
    if (!p || args[3] != 8) {
        return lx_err(LX_EINVAL);
    }
    uint64_t mask = 0;
    if (args[1] && lx_copy_in(f, &mask, args[1], sizeof(mask)) != 0) {
        return lx_err(LX_EFAULT);
    }
    fthread_t *t = finte_proc_current_thread(f);
    if (!t) {
        return lx_err(LX_EINVAL);
    }
    uint64_t old = lx_mask_out(t->sig_blocked);
    if (args[2] && lx_copy_out(f, args[2], &old, sizeof(old)) != 0) {
        return lx_err(LX_EFAULT);
    }
    uint32_t bits = lx_mask_in(mask);
    uint32_t how = (uint32_t)args[0];
    if (how == 0) { /* SIG_BLOCK */
        t->sig_blocked |= bits;
    } else if (how == 1) { /* SIG_UNBLOCK */
        t->sig_blocked &= ~bits;
    } else if (how == 2) { /* SIG_SETMASK */
        t->sig_blocked = bits;
    } else if (args[1]) {
        return lx_err(LX_EINVAL);
    }
    return 0;
}

typedef struct lx_stack {
    uint64_t sp;
    int32_t flags;
    uint32_t pad;
    uint64_t size;
} lx_stack_t;

#define LX_SS_ONSTACK   1
#define LX_SS_DISABLE   2
#define LX_MINSIGSTKSZ  2048u

static int64_t lx_sigaltstack(fflow_t *f, fproc_t *p,
                              const uint64_t args[6])
{
    if (!p) {
        return lx_err(LX_EINVAL);
    }
    fthread_t *t = finte_proc_current_thread(f);
    if (!t) {
        return lx_err(LX_EINVAL);
    }
    lx_stack_t old;
    old.sp = t->altstack_sp;
    old.flags = (int32_t)t->altstack_flags;
    if (t->altstack_active) {
        old.flags |= LX_SS_ONSTACK;
    }
    old.pad = 0;
    old.size = t->altstack_size;
    if (args[1] && lx_copy_out(f, args[1], &old, sizeof(old)) != 0) {
        return lx_err(LX_EFAULT);
    }
    if (!args[0]) {
        return 0;
    }
    lx_stack_t ss;
    if (lx_copy_in(f, &ss, args[0], sizeof(ss)) != 0) {
        return lx_err(LX_EFAULT);
    }
    if (t->altstack_active) {
        return lx_err(LX_EINVAL);
    }
    if (ss.flags & LX_SS_DISABLE) {
        t->altstack_sp = 0;
        t->altstack_size = 0;
        t->altstack_flags = LX_SS_DISABLE;
        return 0;
    }
    if ((ss.flags & ~0x80000000) != 0 || ss.sp == 0 ||
        ss.sp < FPROC_USER_BASE || ss.sp >= FPROC_USER_LIMIT ||
        ss.size < LX_MINSIGSTKSZ ||
        ss.size > FPROC_USER_LIMIT - ss.sp) {
        return lx_err(LX_EINVAL);
    }
    t->altstack_sp = ss.sp;
    t->altstack_size = ss.size;
    t->altstack_flags = (uint32_t)ss.flags;
    return 0;
}

static int64_t lx_wait4(fflow_t *f, fproc_t *p, const uint64_t args[6])
{
    if (!p) {
        return lx_err(LX_EINVAL);
    }
    uint32_t lxopts = (uint32_t)args[2];
    uint32_t opts = lxopts & 3u;
    if (lxopts & 8u) {
        opts |= FPROC_WCONTINUED;
    }
    int rc = finte_proc_waitpid(p, (int32_t)args[0], args[1], (int)opts, 1);
    if (rc < 0) {
        return lx_err(LX_ECHILD);
    }
    if (rc > 0 && args[3]) {
        uint8_t rusage[144];
        finte_memset(rusage, 0, sizeof(rusage));
        if (lx_copy_out(f, args[3], rusage, sizeof(rusage)) != 0) {
            return lx_err(LX_EFAULT);
        }
    }
    return rc;
}

static int64_t lx_kill(fproc_t *p, const uint64_t args[6])
{
    return finte_proc_kill(p, (int32_t)args[0], (uint32_t)args[1]) == 0
               ? 0
               : lx_err(LX_ESRCH);
}

static int64_t lx_tkill(fproc_t *p, const uint64_t args[6])
{
    return finte_proc_tkill(p, (uint32_t)args[0], (uint32_t)args[1]) == 0
               ? 0
               : lx_err(LX_ESRCH);
}

static int64_t lx_tgkill(fproc_t *p, const uint64_t args[6])
{
    if (!p || (uint32_t)args[0] != p->pid) {
        return lx_err(LX_ESRCH);
    }
    return finte_proc_tkill(p, (uint32_t)args[1], (uint32_t)args[2]) == 0
               ? 0
               : lx_err(LX_ESRCH);
}

static int64_t lx_prlimit(fflow_t *f, const uint64_t args[6])
{
    lx_rlimit_t rl;
    rl.cur = FPROC_STACK_MAX_PAGES * 4096ull;
    rl.max = rl.cur;
    if (args[3] && lx_copy_out(f, args[3], &rl, sizeof(rl)) != 0) {
        return lx_err(LX_EFAULT);
    }
    return 0;
}

static int64_t lx_nanosleep(fflow_t *f, const uint64_t args[6])
{
    lx_timespec_t ts;
    if (lx_copy_in(f, &ts, args[0], sizeof(ts)) != 0) {
        return lx_err(LX_EFAULT);
    }
    if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000) {
        return lx_err(LX_EINVAL);
    }
    uint64_t ns = (uint64_t)ts.sec * 1000000000ull + (uint64_t)ts.nsec;
    if (ns > 5000000000ull) {
        ns = 5000000000ull;
    }
    finte_flow_sleep(f, ns);
    if (args[1]) {
        lx_timespec_t rem = {0, 0};
        (void)lx_copy_out(f, args[1], &rem, sizeof(rem));
    }
    return 0;
}

static int64_t lx_sched_getaffinity(fflow_t *f, const uint64_t args[6])
{
    uint64_t len = args[1];
    if (len < 8) {
        return lx_err(LX_EINVAL);
    }
    uint64_t mask = 1;
    if (lx_copy_out(f, args[2], &mask, sizeof(mask)) != 0) {
        return lx_err(LX_EFAULT);
    }
    return 8;
}

static int64_t lx_getcwd(fflow_t *f, const uint64_t args[6])
{
    if (args[1] < 2) {
        return lx_err(LX_ERANGE);
    }
    const char root[2] = {'/', 0};
    if (lx_copy_out(f, args[0], root, sizeof(root)) != 0) {
        return lx_err(LX_EFAULT);
    }
    return 2;
}

static int64_t lx_access(fflow_t *f, fproc_t *p, const uint64_t args[6])
{
    char path[FDISK_PATH_MAX];
    int rc = lx_copy_path(f, path, sizeof(path), args[0]);
    if (rc != 0) {
        return rc;
    }
    char full[FDISK_PATH_MAX];
    if (path[0] != '/') {
        full[0] = '/';
        finte_strlcpy(full + 1, path, sizeof(full) - 1);
    } else {
        finte_strlcpy(full, path, sizeof(full));
    }
    fdfs_stat_t info;
    if (finte_proc_path_stat(p, full, &info) != 0) {
        return lx_err(LX_ENOENT);
    }
    uint32_t need = (uint32_t)args[1] & 7u;
    if (need == 0 || p->euid == 0) {
        return 0;
    }
    uint32_t perm = info.perm ? info.perm
                              : (info.mode == FDISK_MODE_DIR ? 0755u : 0644u);
    uint32_t bits;
    if (p->euid == info.uid) {
        bits = (perm >> 6) & 7u;
    } else if (p->egid == info.gid) {
        bits = (perm >> 3) & 7u;
    } else {
        bits = perm & 7u;
    }
    return (bits & need) == need ? 0 : lx_err(LX_EACCES);
}

typedef struct lx32_oldstat {
    uint16_t dev;
    uint16_t ino;
    uint16_t mode;
    uint16_t nlink;
    uint16_t uid;
    uint16_t gid;
    uint16_t rdev;
    uint16_t pad;
    uint32_t size;
    uint32_t atime;
    uint32_t mtime;
    uint32_t ctime;
} lx32_oldstat_t;

typedef struct lx32_newstat {
    uint16_t dev;
    uint16_t pad1;
    uint32_t ino;
    uint16_t mode;
    uint16_t nlink;
    uint16_t uid;
    uint16_t gid;
    uint16_t rdev;
    uint16_t pad2;
    uint32_t size;
    uint32_t blksize;
    uint32_t blocks;
    uint32_t atime;
    uint32_t unused1;
    uint32_t mtime;
    uint32_t unused2;
    uint32_t ctime;
    uint32_t unused3;
    uint32_t unused4;
    uint32_t unused5;
} lx32_newstat_t;

static void lx32_fill_stat(fproc_t *p, int fd, const char *path,
                           const fdfs_stat_t *info, uint32_t *type,
                           uint32_t *perm, uint32_t *uid, uint32_t *gid,
                           uint64_t *mtime, uint64_t *size)
{
    (void)p;
    (void)path;
    *size = info->size;
    *uid = info->uid;
    *gid = info->gid;
    *mtime = info->mtime;
    *perm = info->perm;
    if (fd >= 0 && fd <= 2) {
        *type = 0020000u; /* character console */
        *perm = 0620u;
    } else if (fd >= 0 && finte_proc_fd_is_pipe(p, fd)) {
        *type = 0010000u; /* FIFO */
        *perm = 0600u;
    } else if (info->mode == FDISK_MODE_DIR) {
        *type = 0040000u;
        if (!*perm) {
            *perm = 0755u;
        }
    } else {
        *type = 0100000u;
        if (!*perm) {
            *perm = 0644u;
        }
    }
}

static int lx32_stat_fd(fflow_t *f, fproc_t *p, uint32_t fd, uint32_t uva,
                        int old_format)
{
    fdfs_stat_t info;
    if (!p || finte_proc_fd_stat(p, (int)fd, &info) != 0) {
        return -LX_EBADF;
    }
    uint32_t type, perm, uid, gid;
    uint64_t mtime, size;
    lx32_fill_stat(p, (int)fd, NULL, &info, &type, &perm, &uid, &gid,
                   &mtime, &size);
    uint32_t mode = type | (perm & 07777u);
    if (old_format) {
        lx32_oldstat_t st;
        finte_memset(&st, 0, sizeof(st));
        st.dev = 1;
        st.ino = (uint16_t)fd + 1u;
        st.mode = (uint16_t)mode;
        st.nlink = 1;
        st.uid = (uint16_t)uid;
        st.gid = (uint16_t)gid;
        st.size = (uint32_t)size;
        st.atime = st.mtime = st.ctime = (uint32_t)mtime;
        if (lx_copy_out(f, uva, &st, sizeof(st)) != 0) {
            return -LX_EFAULT;
        }
        return 0;
    }
    lx32_newstat_t st;
    finte_memset(&st, 0, sizeof(st));
    st.dev = 1;
    st.ino = fd + 1u;
    st.mode = (uint16_t)mode;
    st.nlink = 1;
    st.uid = (uint16_t)uid;
    st.gid = (uint16_t)gid;
    st.size = (uint32_t)size;
    st.blksize = 4096;
    st.blocks = ((uint32_t)size + 511u) / 512u;
    st.atime = (uint32_t)mtime;
    st.mtime = (uint32_t)mtime;
    st.ctime = (uint32_t)mtime;
    if (lx_copy_out(f, uva, &st, sizeof(st)) != 0) {
        return -LX_EFAULT;
    }
    return 0;
}

static int lx32_stat_path(fflow_t *f, fproc_t *p, uint32_t path_uva,
                          uint32_t st_uva, int old_format)
{
    char path[FDISK_PATH_MAX];
    int rc = lx_copy_path(f, path, sizeof(path), path_uva);
    if (rc != 0) {
        return rc;
    }
    fdfs_stat_t info;
    if (finte_proc_path_stat(p, path, &info) != 0) {
        return -LX_ENOENT;
    }
    uint32_t type, perm, uid, gid;
    uint64_t mtime, size;
    lx32_fill_stat(p, -1, path, &info, &type, &perm, &uid, &gid, &mtime,
                   &size);
    uint32_t mode = type | (perm & 07777u);
    if (old_format) {
        lx32_oldstat_t st;
        finte_memset(&st, 0, sizeof(st));
        st.dev = 1;
        st.ino = 1;
        st.mode = (uint16_t)mode;
        st.nlink = 1;
        st.uid = (uint16_t)uid;
        st.gid = (uint16_t)gid;
        st.size = (uint32_t)size;
        st.atime = st.mtime = st.ctime = (uint32_t)mtime;
        if (lx_copy_out(f, st_uva, &st, sizeof(st)) != 0) {
            return -LX_EFAULT;
        }
        return 0;
    }
    lx32_newstat_t st;
    finte_memset(&st, 0, sizeof(st));
    st.dev = 1;
    st.ino = 1;
    st.mode = (uint16_t)mode;
    st.nlink = 1;
    st.uid = (uint16_t)uid;
    st.gid = (uint16_t)gid;
    st.size = (uint32_t)size;
    st.blksize = 4096;
    st.blocks = ((uint32_t)size + 511u) / 512u;
    st.atime = (uint32_t)mtime;
    st.mtime = (uint32_t)mtime;
    st.ctime = (uint32_t)mtime;
    if (lx_copy_out(f, st_uva, &st, sizeof(st)) != 0) {
        return -LX_EFAULT;
    }
    return 0;
}

static int lx32_brk(fproc_t *p, uint32_t requested)
{
    if (!p || !p->space) {
        return -LX_ENOMEM;
    }
    uint64_t cur = p->linux_brk;
    if (requested < p->linux_end_code) {
        return (int)cur;
    }
    if (requested == 0 || requested < p->linux_brk_end) {
        if (requested == 0 || requested < cur) {
            uint64_t new_end = ((uint64_t)requested + 4095u) & ~4095ull;
            if (new_end < p->linux_brk_end) {
                for (uint64_t va = new_end; va < p->linux_brk_end;
                     va += 4096u) {
                    uint64_t pa = 0;
                    if (finte_as_unmap(p->space, va, &pa) == 0 && pa) {
                        finte_as_free_page(p->space,
                                           (void *)(uintptr_t)pa);
                    }
                }
                p->linux_brk_end = new_end;
            }
            p->linux_brk = requested;
            return (int)requested;
        }
        p->linux_brk = requested;
        return (int)requested;
    }
    uint64_t start = p->linux_brk_end;
    uint64_t end = ((uint64_t)requested + 4095u) & ~4095ull;
    if (end > p->stack_low - 16384u || end < start) {
        return (int)p->linux_brk;
    }
    for (uint64_t va = start; va < end; va += 4096u) {
        if (finte_as_translate(p->space, va, 0) != 0) {
            continue;
        }
        void *page = finte_as_alloc_page(p->space);
        if (!page) {
            return (int)p->linux_brk;
        }
        if (finte_as_map(p->space, va, (uint64_t)(uintptr_t)page,
                         FPROC_PROT_READ | FPROC_PROT_WRITE) != 0) {
            finte_as_free_page(p->space, page);
            return (int)p->linux_brk;
        }
    }
    p->linux_brk_end = end;
    p->linux_brk = requested;
    return (int)requested;
}

static int lx32_ioctl(fflow_t *f, uint64_t request, uint64_t uva)
{
    if (request == LX_TCGETS || request == 0x5405u) {
        uint8_t term[36];
        finte_memset(term, 0, sizeof(term));
        size_t len = request == LX_TCGETS ? sizeof(term) : 18u;
        if (uva && lx_copy_out(f, uva, term, len) != 0) {
            return -LX_EFAULT;
        }
        return 0;
    }
    if (request == 0x5402u || request == 0x5403u || request == 0x5404u ||
        request == 0x5406u || request == 0x5407u || request == 0x5408u) {
        return 0;
    }
    if (request == LX_TIOCGWINSZ) {
        uint16_t ws[4] = {25, 80, 0, 0};
        if (uva && lx_copy_out(f, uva, ws, sizeof(ws)) != 0) {
            return -LX_EFAULT;
        }
        return 0;
    }
    return 0;
}

int64_t finte_linux32_proc_syscall(fproc_t *p, uint32_t nr,
                                   const uint32_t args[6], void *frame)
{
    fflow_t *f = lx_flow();
    if (!f || !p || !p->abi32 || !p->flow ||
        p->flow->persona != FINTE_PERSONA_LINUX) {
        return lx_err(LX_ENOSYS);
    }
    switch (nr) {
    case 1: /* exit */
        finte_flow_exit(f, (int)(args[0] & 0xFFu));
        return 0;
    case 2: { /* fork */
        if (!frame) {
            return lx_err(LX_ENOSYS);
        }
        uint64_t r = finte_proc_linux_fork(p, (const uint64_t *)frame);
        return r > 0 && r < 0x80000000ull ? (int64_t)(uint32_t)r
                                          : (int64_t)r;
    }
    case 3: /* read */
        return lx_read(f, p, args[0], args[1], args[2]);
    case 4: /* write */
        return lx_write(f, p, args[0], args[1], args[2]);
    case 5: /* open */
        return lx_openat(f, p, (uint64_t)(int64_t)LX_AT_FDCWD, args[0],
                         args[1]);
    case 6: /* close */
        return finte_proc_fd_close(p, (int)args[0]) == 0 ? 0
                                                         : lx_err(LX_EBADF);
    case 7: { /* waitpid */
        int rc = finte_proc_waitpid(p, (int32_t)args[0], args[1],
                                    (int)args[2], 1);
        if (rc < 0) {
            return lx_err(LX_ECHILD);
        }
        return rc;
    }
    case 8: /* creat */
        return lx_openat(f, p, (uint64_t)(int64_t)LX_AT_FDCWD, args[0],
                         LX_O_CREAT | LX_O_WRONLY | LX_O_TRUNC);
    case 10: /* unlink */
        return lx_err(LX_ENOSYS);
    case 12: /* chdir */
        return 0;
    case 13: { /* time */
        uint32_t sec = (uint32_t)(hal_now_ns() / 1000000000ull);
        if (args[0] && lx_copy_out(f, args[0], &sec, sizeof(sec)) != 0) {
            return lx_err(LX_EFAULT);
        }
        return sec;
    }
    case 19: { /* lseek */
        int64_t r = finte_proc_fd_seek(p, (int)args[0], (int64_t)(int32_t)args[1],
                                       (int)args[2]);
        return r < 0 ? lx_err(LX_EINVAL) : r;
    }
    case 20: /* getpid */
        return p->pid;
    case 23: { /* setuid */
        uint32_t v = args[0];
        if (p->euid == 0) {
            p->uid = p->euid = p->suid = v;
        } else if (v == p->uid || v == p->suid) {
            p->euid = v;
        } else {
            return lx_err(LX_EPERM);
        }
        return 0;
    }
    case 24:
        return p->uid;
    case 27: /* alarm */
        return 0;
    case 33: { /* access */
        uint64_t a64[6] = { args[0], args[1], 0, 0, 0, 0 };
        return lx_access(f, p, a64);
    }
    case 34:
        return 0;
    case 36: /* sync */
        return finte_disk_sync() == 0 ? 0 : lx_err(LX_EIO);
    case 37: /* kill */
        return finte_proc_kill(p, (int32_t)args[0], args[1]) == 0
                   ? 0
                   : lx_err(LX_ESRCH);
    case 38: /* rename */
        return lx_err(LX_ENOSYS);
    case 39: /* mkdir */
        return lx_err(LX_ENOSYS);
    case 40: /* rmdir */
        return lx_err(LX_ENOSYS);
    case 41: { /* dup */
        int fd = finte_proc_fd_dup(p, (int)args[0]);
        return fd < 0 ? lx_err(LX_EBADF) : fd;
    }
    case 42: { /* pipe */
        int fds[2];
        if (finte_proc_fd_pipe(p, fds) != 0) {
            return lx_err(LX_EMFILE);
        }
        uint32_t out[2] = { (uint32_t)fds[0], (uint32_t)fds[1] };
        if (lx_copy_out(f, args[0], out, sizeof(out)) != 0) {
            finte_proc_fd_close(p, fds[0]);
            finte_proc_fd_close(p, fds[1]);
            return lx_err(LX_EFAULT);
        }
        return 0;
    }
    case 43: { /* times */
        uint32_t tms[4] = {0, 0, 0, 0};
        if (args[0] && lx_copy_out(f, args[0], tms, sizeof(tms)) != 0) {
            return lx_err(LX_EFAULT);
        }
        return (int64_t)(hal_now_ns() / 10000000ull);
    }
    case 45: /* brk */
        return lx32_brk(p, args[0]);
    case 46: { /* setgid */
        uint32_t v = args[0];
        if (p->euid == 0) {
            p->gid = p->egid = p->sgid = v;
        } else if (v == p->gid || v == p->sgid) {
            p->egid = v;
        } else {
            return lx_err(LX_EPERM);
        }
        return 0;
    }
    case 47:
        return p->gid;
    case 48: { /* old signal() */
        if (args[0] < 1 || args[0] >= FPROC_MAX_SIGNALS ||
            args[0] == FPROC_SIGKILL || args[0] == FPROC_SIGSTOP) {
            return lx_err(LX_EINVAL);
        }
        uint64_t old = p->sigs[args[0]].handler;
        p->sigs[args[0]].handler = args[1];
        p->sigs[args[0]].flags = 0;
        p->sigs[args[0]].mask = 0;
        return (int64_t)old;
    }
    case 49:
        return p->euid;
    case 50:
        return p->egid;
    case 54: /* ioctl */
        return lx32_ioctl(f, args[1], args[2]);
    case 55: { /* fcntl */
        int r = finte_proc_fd_fcntl(p, (int)args[0], (int)args[1],
                                    (long)(int32_t)args[2]);
        return r < 0 ? lx_err(LX_EBADF) : r;
    }
    case 57: /* setpgid */
        return 0;
    case 60: /* umask */
        return 022;
    case 63: { /* dup2 */
        int fd = finte_proc_fd_dup2(p, (int)args[0], (int)args[1]);
        return fd < 0 ? lx_err(LX_EBADF) : fd;
    }
    case 64:
        return p->parent ? p->parent->pid : 0;
    case 65:
        return p->pgid;
    case 66:
        return p->pid;
    case 67: /* old sigaction */
        if (args[0] < 1 || args[0] >= FPROC_MAX_SIGNALS ||
            args[0] == FPROC_SIGKILL || args[0] == FPROC_SIGSTOP) {
            return lx_err(LX_EINVAL);
        }
        if (args[2]) {
            uint32_t old[4] = { (uint32_t)p->sigs[args[0]].handler,
                                (uint32_t)p->sigs[args[0]].mask,
                                p->sigs[args[0]].flags,
                                (uint32_t)p->sigs[args[0]].restorer };
            if (lx_copy_out(f, args[2], old, sizeof(old)) != 0) {
                return lx_err(LX_EFAULT);
            }
        }
        if (args[1]) {
            uint32_t act[4];
            if (lx_copy_in(f, act, args[1], sizeof(act)) != 0) {
                return lx_err(LX_EFAULT);
            }
            p->sigs[args[0]].handler = act[0];
            p->sigs[args[0]].mask = act[1];
            p->sigs[args[0]].flags = act[2];
            p->sigs[args[0]].restorer = act[3];
        }
        return 0;
    case 68:
    case 69:
        return 0;
    case 75: /* setrlimit */
        return 0;
    case 76: { /* getrlimit */
        uint32_t rl[2] = { 256u * 1024u * 1024u, 256u * 1024u * 1024u };
        if (args[1] && lx_copy_out(f, args[1], rl, sizeof(rl)) != 0) {
            return lx_err(LX_EFAULT);
        }
        return 0;
    }
    case 78: { /* gettimeofday */
        uint64_t ns = hal_now_ns();
        uint32_t tv[2] = { (uint32_t)(ns / 1000000000ull),
                           (uint32_t)((ns % 1000000000ull) / 1000ull) };
        if (args[0] && lx_copy_out(f, args[0], tv, sizeof(tv)) != 0) {
            return lx_err(LX_EFAULT);
        }
        if (args[1]) {
            uint32_t tz[2] = {0, 0};
            if (lx_copy_out(f, args[1], tz, sizeof(tz)) != 0) {
                return lx_err(LX_EFAULT);
            }
        }
        return 0;
    }
    case 82: /* old select(buffer of 5 longs) */
        return lx_err(LX_ENOSYS);
    case 84: /* old lstat */
        return lx32_stat_path(f, p, args[0], args[1], 1);
    case 85: /* readlink */
        return lx_err(LX_EINVAL);
    case 86: { /* uselib: load an a.out shared library at its linked base */
        char path[FDISK_PATH_MAX];
        int rc = lx_copy_path(f, path, sizeof(path), args[0]);
        if (rc != 0) {
            return rc;
        }
        int urc = finte_proc_linux32_uselib(p, path);
        if (urc == 0) {
            return 0;
        }
        return lx_err(urc == FINTE_ERR_NOENT ? LX_ENOENT
                       : (urc == FINTE_ERR_NOMEM ? LX_ENOMEM : LX_ENOEXEC));
    }
    case 89: /* readdir */
        return lx_err(LX_ENOSYS);
    case 90: { /* old mmap(struct mmap_arg_struct *) */
        uint32_t m[6];
        if (lx_copy_in(f, m, args[0], sizeof(m)) != 0) {
            return lx_err(LX_EFAULT);
        }
        if ((m[3] & 0x20u) == 0) {
            return lx_err(LX_ENOSYS);
        }
        uint32_t prot = m[2] & 7u;
        uint64_t fprot = FPROC_PROT_READ;
        if (prot & 2u) {
            fprot |= FPROC_PROT_WRITE;
        }
        if (prot & 4u) {
            fprot |= FPROC_PROT_EXEC;
        }
        uint64_t va = finte_proc_mmap_anon(p, m[0], m[1], fprot);
        if (!va || va > 0xFFFFFFFFull) {
            return lx_err(LX_ENOMEM);
        }
        return (int64_t)va;
    }
    case 91: { /* munmap */
        return finte_proc_munmap(p, args[0], args[1]) == 0
                   ? 0
                   : lx_err(LX_EINVAL);
    }
    case 104: /* setitimer */
        return 0;
    case 105: /* getitimer */
        return 0;
    case 106: /* new stat */
    case 107: /* new lstat */
        return lx32_stat_path(f, p, args[0], args[1], 0);
    case 108: /* new fstat */
        return lx32_stat_fd(f, p, args[0], args[1], 0);
    case 18: /* old stat */
        return lx32_stat_path(f, p, args[0], args[1], 1);
    case 28: /* old fstat */
        return lx32_stat_fd(f, p, args[0], args[1], 1);
    case 114: { /* wait4 */
        int rc = finte_proc_waitpid(p, (int32_t)args[0], args[1],
                                    (int)args[2], 1);
        if (rc < 0) {
            return lx_err(LX_ECHILD);
        }
        if (rc > 0 && args[3]) {
            uint8_t usage[72];
            finte_memset(usage, 0, sizeof(usage));
            if (lx_copy_out(f, args[3], usage, sizeof(usage)) != 0) {
                return lx_err(LX_EFAULT);
            }
        }
        return rc;
    }
    case 118: /* fsync */
        return finte_disk_sync() == 0 ? 0 : lx_err(LX_EIO);
    case 122: { /* uname */
        char u[6 * 65];
        finte_memset(u, 0, sizeof(u));
        finte_strlcpy(u, "Linux", 65);
        finte_strlcpy(u + 65, "finte", 65);
        finte_strlcpy(u + 130, "1.0.0", 65);
        finte_strlcpy(u + 195, "#1", 65);
        finte_strlcpy(u + 260, "i586", 65);
        finte_strlcpy(u + 325, "(none)", 65);
        if (args[0] && lx_copy_out(f, args[0], u, sizeof(u)) != 0) {
            return lx_err(LX_EFAULT);
        }
        return 0;
    }
    case 125: /* mprotect */
        return 0;
    default:
        return lx_err(LX_ENOSYS);
    }
}

uint64_t finte_linux_proc_syscall(fproc_t *p, uint64_t nr,
                                  const uint64_t args[6], void *frame)
{
    fflow_t *f = lx_flow();
    (void)frame;
    if (!f || !p || !p->flow || p->abi32 ||
        p->flow->persona != FINTE_PERSONA_LINUX) {
        return (uint64_t)lx_err(LX_ENOSYS);
    }
    switch (nr) {
    case FINTE_NR_write:
        return (uint64_t)lx_write(f, p, args[0], args[1], args[2]);
    case FINTE_NR_read:
        return (uint64_t)lx_read(f, p, args[0], args[1], args[2]);
    case FINTE_NR_pread64:
        return (uint64_t)lx_pread(f, p, args);
    case FINTE_NR_pwrite64:
        return (uint64_t)lx_pwrite(f, p, args);
    case FINTE_NR_readv:
        return (uint64_t)lx_readv(f, p, args);
    case FINTE_NR_writev:
        return (uint64_t)lx_writev(f, p, args);
    case FINTE_NR_socket:
        return (uint64_t)lx_socket(p, args);
    case FINTE_NR_connect:
        return (uint64_t)lx_connect(p, args);
    case FINTE_NR_accept:
        return (uint64_t)lx_accept4(p, args, 0);
    case FINTE_NR_bind:
        return (uint64_t)lx_bind(p, args);
    case FINTE_NR_listen:
        return (uint64_t)lx_listen(p, args);
    case FINTE_NR_accept4:
        return (uint64_t)lx_accept4(p, args, (int)args[3]);
    case FINTE_NR_sendto:
        return (uint64_t)lx_sendto(p, args);
    case FINTE_NR_recvfrom:
        return (uint64_t)lx_recvfrom(p, args);
    case FINTE_NR_recvmsg:
        return (uint64_t)lx_recvmsg(p, args);
    case FINTE_NR_sendmsg:
        return (uint64_t)lx_err(LX_EOPNOTSUPP);
    case FINTE_NR_poll:
        return (uint64_t)lx_poll(f, p, args[0], args[1], (int)args[2]);
    case FINTE_NR_ppoll:
        return (uint64_t)lx_ppoll(f, p, args);
    case FINTE_NR_close:
        if (!lx_fd_valid(p, args[0])) {
            return (uint64_t)lx_err(LX_EBADF);
        }
        return finte_proc_fd_close(p, (int)args[0]) == 0
                   ? 0
                   : (uint64_t)lx_err(LX_EBADF);
    case FINTE_NR_open:
        return (uint64_t)lx_openat(f, p, (uint64_t)(int64_t)LX_AT_FDCWD,
                                   args[0], args[1]);
    case FINTE_NR_openat:
        return (uint64_t)lx_openat(f, p, args[0], args[1], args[2]);
    case FINTE_NR_lseek: {
        if (!lx_fd_valid(p, args[0])) {
            return (uint64_t)lx_err(LX_EBADF);
        }
        if (args[2] > 2) {
            return (uint64_t)lx_err(LX_EINVAL);
        }
        int64_t r = finte_proc_fd_seek(p, (int)args[0], (int64_t)args[1],
                                       (int)args[2]);
        return r < 0 ? (uint64_t)lx_err(LX_EINVAL) : (uint64_t)r;
    }
    case FINTE_NR_fstat:
        return (uint64_t)lx_stat_fd(f, p, args[0], args[1]);
    case FINTE_NR_stat:
    case FINTE_NR_lstat:
        return (uint64_t)lx_stat_path(f, p, args[0], args[1]);
    case FINTE_NR_newfstatat:
        return (uint64_t)lx_stat_path(f, p, args[1], args[2]);
    case FINTE_NR_access:
        return (uint64_t)lx_access(f, p, args);
    case FINTE_NR_brk:
        return (uint64_t)lx_brk(p, args[0]);
    case FINTE_NR_mmap:
        return (uint64_t)lx_mmap(f, p, args);
    case FINTE_NR_munmap:
        return finte_proc_munmap(p, args[0], args[1]) == 0
                   ? 0
                   : (uint64_t)lx_err(LX_EINVAL);
    case FINTE_NR_mprotect:
        return (uint64_t)lx_mprotect(f, p, args);
    case FINTE_NR_madvise:
        return 0;
    case FINTE_NR_getpid:
        return p->pid;
    case FINTE_NR_gettid: {
        fthread_t *t = finte_proc_current_thread(f);
        return (t && t->linux_tid) ? t->linux_tid : p->pid;
    }
    case FINTE_NR_getppid:
        return p->parent ? p->parent->pid : 0;
    case FINTE_NR_gettimeofday:
        return (uint64_t)lx_gettimeofday(f, args);
    case FINTE_NR_getuid:
        return p->uid;
    case FINTE_NR_geteuid:
        return p->euid;
    case FINTE_NR_getgid:
        return p->gid;
    case FINTE_NR_getegid:
        return p->egid;
    case FINTE_NR_setuid: {
        uint32_t v = (uint32_t)args[0];
        if (p->euid == 0) {
            p->uid = v;
            p->euid = v;
            p->suid = v;
        } else if (v == p->uid || v == p->suid) {
            p->euid = v;
        } else {
            return (uint64_t)lx_err(LX_EPERM);
        }
        return 0;
    }
    case FINTE_NR_setgid: {
        uint32_t v = (uint32_t)args[0];
        if (p->euid == 0) {
            p->gid = v;
            p->egid = v;
            p->sgid = v;
        } else if (v == p->gid || v == p->sgid) {
            p->egid = v;
        } else {
            return (uint64_t)lx_err(LX_EPERM);
        }
        return 0;
    }
    case FINTE_NR_arch_prctl:
        return (uint64_t)lx_arch_prctl(f, p, args);
    case FINTE_NR_set_tid_address: {
        fthread_t *t = finte_proc_current_thread(f);
        if (t) {
            t->clear_child_tid = args[0];
        }
        p->clear_child_tid = args[0];
        return (t && t->linux_tid) ? t->linux_tid : p->pid;
    }
    case FINTE_NR_set_robust_list:
        p->robust_list = args[0];
        return 0;
    case FINTE_NR_ioctl:
        return (uint64_t)lx_ioctl(f, p, args);
    case FINTE_NR_uname:
        return (uint64_t)lx_uname(f, args);
    case FINTE_NR_getrandom:
        return (uint64_t)lx_getrandom(f, args);
    case FINTE_NR_clock_gettime:
        return (uint64_t)lx_clock_gettime(f, args);
    case FINTE_NR_clock_getres:
        return (uint64_t)lx_clock_getres(f, args);
    case FINTE_NR_nanosleep:
        return (uint64_t)lx_nanosleep(f, args);
    case FINTE_NR_sched_getaffinity:
        return (uint64_t)lx_sched_getaffinity(f, args);
    case FINTE_NR_getcwd:
        return (uint64_t)lx_getcwd(f, args);
    case FINTE_NR_prlimit64:
        return (uint64_t)lx_prlimit(f, args);
    case FINTE_NR_futex:
        return (uint64_t)lx_futex(f, p, args);
    case FINTE_NR_clone:
        return (uint64_t)lx_clone(f, p, args, frame);
    case FINTE_NR_fork:
        return finte_proc_linux_fork(p, (const uint64_t *)frame);
    case FINTE_NR_execve:
        return finte_proc_linux_exec(p, args[0], args[1], args[2], frame);
    case FINTE_NR_wait4:
        return (uint64_t)lx_wait4(f, p, args);
    case FINTE_NR_kill:
        return (uint64_t)lx_kill(p, args);
    case FINTE_NR_tkill:
        return (uint64_t)lx_tkill(p, args);
    case FINTE_NR_tgkill:
        return (uint64_t)lx_tgkill(p, args);
    case FINTE_NR_rt_sigaction:
        return (uint64_t)lx_sigaction(f, p, args);
    case FINTE_NR_rt_sigprocmask:
        return (uint64_t)lx_sigprocmask(f, p, args);
    case FINTE_NR_rt_sigreturn: {
        fthread_t *t = finte_proc_current_thread(f);
        if (!p || !t || !t->sig_frame_valid || !t->sig_frame) {
            return (uint64_t)lx_err(LX_EINVAL);
        }
        t->sig_blocked = t->sig_saved_mask;
        t->altstack_active = 0;
        t->sig_frame_valid = 0;
        return fproc_arch()->signal_restore(frame, t->sig_frame);
    }
    case FINTE_NR_sigaltstack:
        return (uint64_t)lx_sigaltstack(f, p, args);
    case FINTE_NR_setitimer:
        return 0;
    case FINTE_NR_fcntl: {
        if (!p || !finte_proc_fd_valid(p, args[0])) {
            return (uint64_t)lx_err(LX_EBADF);
        }
        int cmd = (int)args[1];
        if (cmd < FPROC_F_DUPFD || cmd > FPROC_F_SETFL) {
            return (uint64_t)lx_err(LX_EINVAL);
        }
        if (cmd == FPROC_F_DUPFD && (int32_t)args[2] < 0) {
            return (uint64_t)lx_err(LX_EINVAL);
        }
        int r = finte_proc_fd_fcntl(p, (int)args[0], cmd, (long)args[2]);
        if (r < 0) {
            return (uint64_t)lx_err(LX_EBADF);
        }
        if (cmd == FPROC_F_GETFL) {
            uint32_t fl = (uint32_t)r;
            uint32_t out = 0;
            if ((fl & FPROC_OPEN_READ) && (fl & FPROC_OPEN_WRITE)) {
                out = LX_O_RDWR;
            } else if (fl & FPROC_OPEN_WRITE) {
                out = LX_O_WRONLY;
            }
            return out;
        }
        return (uint64_t)r;
    }
    case FINTE_NR_sched_yield:
        finte_flow_yield(f);
        return 0;
    case FINTE_NR_exit:
        finte_flow_exit(f, (int)args[0]);
        return 0;
    case FINTE_NR_exit_group:
        if (f && f->live_threads > 1) {
            (void)finte_flow_terminate(f->self, (int)args[0]);
        }
        finte_flow_exit(f, (int)args[0]);
        return 0;
    case FINTE_NR_dup: {
        if (!lx_fd_valid(p, args[0])) {
            return (uint64_t)lx_err(LX_EBADF);
        }
        int fd = finte_proc_fd_dup(p, (int)args[0]);
        return fd < 0 ? (uint64_t)lx_err(LX_EBADF) : (uint64_t)fd;
    }
    case FINTE_NR_dup2: {
        if (!lx_fd_valid(p, args[0]) || args[1] > 0x7FFFFFFFull) {
            return (uint64_t)lx_err(LX_EBADF);
        }
        int fd = finte_proc_fd_dup2(p, (int)args[0], (int)args[1]);
        return fd < 0 ? (uint64_t)lx_err(LX_EBADF) : (uint64_t)fd;
    }
    case FINTE_NR_readlink:
        return (uint64_t)lx_err(LX_EINVAL); /* no symlinks */
    default:
        return (uint64_t)lx_err(LX_ENOSYS);
    }
}
