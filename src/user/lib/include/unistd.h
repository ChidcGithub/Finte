#ifndef FINTE_USER_UNISTD_H
#define FINTE_USER_UNISTD_H

#include <stddef.h>

#define O_RDONLY 0x1
#define O_WRONLY 0x2
#define O_RDWR   0x3
#define O_CREAT  0x4
#define O_TRUNC  0x8

#define WNOHANG 1
#define SIGINT  2
#define SIGKILL 9
#define SIGTERM 15

int open(const char *path, int flags);
long read(int fd, void *buf, size_t len);
long write(int fd, const void *buf, size_t len);
int close(int fd);
long lseek(int fd, long offset, int whence);
void *mmap(void *addr, size_t len, int prot);
int munmap(void *addr, size_t len);
int getpid(void);
int fork(void);
int exec_args(const char *path, char *const argv[], int argc);
int waitpid(int pid, int *status, int options);
int pipe(int fds[2]);
int dup(int fd);
int dup2(int oldfd, int newfd);
int sync(void);
int kill(int pid, int sig);
void _exit(int code) __attribute__((noreturn));

#endif /* FINTE_USER_UNISTD_H */
