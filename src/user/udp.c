/* Userland UDP client: socket/bind/sendto/recvfrom over the native ABI. */
#include "syscall.h"

#define SYS_READ 3
#define SYS_CLOSE 5
#define SYS_WRITE_FD 14
#define SYS_EXIT 60
#define SYS_SOCKET 240
#define SYS_BIND 244
#define SYS_SENDTO 245
#define SYS_RECVFROM 246

#define PORT 45679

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

static void put_ip_port(const unsigned char *sa)
{
    char line[32];
    int n = 0;
    for (int i = 0; i < 4; i++) {
        unsigned v = sa[4 + i];
        char tmp[3];
        int m = 0;
        if (i) {
            line[n++] = '.';
        }
        if (v == 0) {
            tmp[m++] = '0';
        }
        while (v) {
            tmp[m++] = (char)('0' + v % 10);
            v /= 10;
        }
        while (m) {
            line[n++] = tmp[--m];
        }
    }
    line[n++] = ':';
    unsigned p = ((unsigned)sa[2] << 8) | sa[3];
    char tmp[5];
    int m = 0;
    if (p == 0) {
        tmp[m++] = '0';
    }
    while (p) {
        tmp[m++] = (char)('0' + p % 10);
        p /= 10;
    }
    while (m) {
        line[n++] = tmp[--m];
    }
    line[n] = 0;
    print(line);
}

void _start(void)
{
    int fd = (int)sc(SYS_SOCKET, 2, 2, 0); /* AF_INET, SOCK_DGRAM */
    if (fd < 0) {
        print("user udp: socket failed\n");
        sc(SYS_EXIT, 1, 0, 0);
        for (;;) {
        }
    }

    unsigned char local[16];
    for (int i = 0; i < 16; i++) {
        local[i] = 0;
    }
    local[0] = 2;
    local[2] = (PORT >> 8) & 0xFF;
    local[3] = PORT & 0xFF;
    if (sc(SYS_BIND, fd, (long)local, 16) < 0) {
        print("user udp: bind failed\n");
        sc(SYS_CLOSE, fd, 0, 0);
        sc(SYS_EXIT, 1, 0, 0);
        for (;;) {
        }
    }

    unsigned char dst[16];
    for (int i = 0; i < 16; i++) {
        dst[i] = 0;
    }
    dst[0] = 2;
    dst[2] = (PORT >> 8) & 0xFF;
    dst[3] = PORT & 0xFF;
    dst[4] = 10;
    dst[5] = 0;
    dst[6] = 2;
    dst[7] = 2;

    const char *hello = "finte-udp";
    long n = fuser_syscall6(SYS_SENDTO, fd, (long)hello,
                            (long)slen(hello), 0, (long)dst, 16);
    if (n != (long)slen(hello)) {
        print("user udp: sendto failed\n");
        sc(SYS_CLOSE, fd, 0, 0);
        sc(SYS_EXIT, 1, 0, 0);
        for (;;) {
        }
    }

    char reply[128];
    unsigned char from[16];
    unsigned int fromlen = 16;
    n = fuser_syscall6(SYS_RECVFROM, fd, (long)reply,
                       (long)sizeof(reply) - 1, 0, (long)from,
                       (long)&fromlen);
    sc(SYS_CLOSE, fd, 0, 0);
    if (n <= 0) {
        print("user udp: recvfrom failed\n");
        sc(SYS_EXIT, 1, 0, 0);
        for (;;) {
        }
    }
    reply[n] = 0;
    print("user udp: from ");
    put_ip_port(from);
    print(" ");
    print(reply);
    print("\n");
    if (slen(reply) != 13 || reply[0] != 'u' || reply[1] != 'd') {
        print("user udp: bad payload\n");
        sc(SYS_EXIT, 1, 0, 0);
        for (;;) {
        }
    }
    print("user udp: OK\n");
    sc(SYS_EXIT, 0, 0, 0);
    for (;;) {
    }
}
