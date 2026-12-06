#include <unistd.h>
#include <string.h>
#include "syscall.h"

#define SYS_READ     3
#define SYS_OPEN     4
#define SYS_CLOSE    5
#define SYS_LSEEK    6
#define SYS_MMAP     7
#define SYS_MUNMAP   8
#define SYS_WRITE_FD 14
#define SYS_GETPID   39
#define SYS_EXIT     60

int open(const char *path, int flags)
{
    if (!path) {
        return -1;
    }
    long len = (long)strlen(path);
    return (int)fuser_syscall(SYS_OPEN, (long)path, flags, len);
}

long read(int fd, void *buf, size_t len)
{
    return fuser_syscall(SYS_READ, fd, (long)buf, (long)len);
}

long write(int fd, const void *buf, size_t len)
{
    return fuser_syscall(SYS_WRITE_FD, fd, (long)buf, (long)len);
}

int close(int fd)
{
    return (int)fuser_syscall(SYS_CLOSE, fd, 0, 0);
}

long lseek(int fd, long offset, int whence)
{
    return fuser_syscall(SYS_LSEEK, fd, offset, whence);
}

void *mmap(void *addr, size_t len, int prot)
{
    long va = fuser_syscall(SYS_MMAP, (long)addr, (long)len, prot);
    return va > 0 ? (void *)va : NULL;
}

int munmap(void *addr, size_t len)
{
    return (int)fuser_syscall(SYS_MUNMAP, (long)addr, (long)len, 0);
}

int getpid(void)
{
    return (int)fuser_syscall(SYS_GETPID, 0, 0, 0);
}

void _exit(int code)
{
    fuser_syscall(SYS_EXIT, code, 0, 0);
    for (;;) {
    }
}
