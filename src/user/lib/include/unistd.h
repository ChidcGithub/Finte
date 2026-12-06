#ifndef FINTE_USER_UNISTD_H
#define FINTE_USER_UNISTD_H

#include <stddef.h>

#define O_RDONLY 0x1
#define O_WRONLY 0x2
#define O_RDWR   0x3
#define O_CREAT  0x4
#define O_TRUNC  0x8

int open(const char *path, int flags);
long read(int fd, void *buf, size_t len);
long write(int fd, const void *buf, size_t len);
int close(int fd);
long lseek(int fd, long offset, int whence);
void *mmap(void *addr, size_t len, int prot);
int munmap(void *addr, size_t len);
int getpid(void);
void _exit(int code) __attribute__((noreturn));

#endif /* FINTE_USER_UNISTD_H */
