/* Userland TCP client: socket/connect/write/read/close over the native ABI. */
#include "syscall.h"

#define SYS_READ 3
#define SYS_CLOSE 5
#define SYS_WRITE_FD 14
#define SYS_EXIT 60
#define SYS_SOCKET 240
#define SYS_CONNECT 241

#define PORT 45678

static long sc(long nr, long a, long b, long c)
{
    return fuser_syscall(nr, a, b, c);
}

static unsigned long slen(const char *s)
{
    unsigned long n = 0;
    while (s[n]) {
        n++;
    }
    return n;
}

static void print(const char *s)
{
    sc(SYS_WRITE_FD, 1, (long)s, (long)slen(s));
}

void _start(void)
{
    int fd = (int)sc(SYS_SOCKET, 2, 1, 0); /* AF_INET, SOCK_STREAM */
    if (fd < 0) {
        print("user net: socket failed\n");
        sc(SYS_EXIT, 1, 0, 0);
        for (;;) {
        }
    }
    unsigned char sa[16];
    for (int i = 0; i < 16; i++) {
        sa[i] = 0;
    }
    sa[0] = 2;              /* AF_INET, host order */
    sa[2] = (PORT >> 8) & 0xFF;
    sa[3] = PORT & 0xFF;
    sa[4] = 10;
    sa[5] = 0;
    sa[6] = 2;
    sa[7] = 2;
    if (sc(SYS_CONNECT, fd, (long)sa, 16) < 0) {
        print("user net: connect failed\n");
        sc(SYS_CLOSE, fd, 0, 0);
        sc(SYS_EXIT, 1, 0, 0);
        for (;;) {
        }
    }
    const char *hello = "finte-hello";
    if (sc(SYS_WRITE_FD, fd, (long)hello, (long)slen(hello)) < 0) {
        print("user net: write failed\n");
        sc(SYS_CLOSE, fd, 0, 0);
        sc(SYS_EXIT, 1, 0, 0);
        for (;;) {
        }
    }
    char reply[64];
    long n = sc(SYS_READ, fd, (long)reply, sizeof(reply) - 1);
    if (n > 0) {
        reply[n] = 0;
        print("user net: received ");
        print(reply);
        print("\n");
    }
    sc(SYS_CLOSE, fd, 0, 0);
    if (n <= 0) {
        print("user net: read failed\n");
        sc(SYS_EXIT, 1, 0, 0);
        for (;;) {
        }
    }
    print("user net: OK\n");
    sc(SYS_EXIT, 0, 0, 0);
    for (;;) {
    }
}
