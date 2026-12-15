/* User-to-user capability transfer: send the channel cap from pid 1 to pid 2,
 * then have pid 2 use the received cap to send a message back. Also verifies
 * capability inheritance across fork and preservation across exec, and that a
 * process launched without a namespace capability cannot use path helpers. */
#include <service.h>
#include "syscall.h"

#define SYS_WRITE 1
#define SYS_OPEN 4
#define SYS_FORK 9
#define SYS_EXEC 10
#define SYS_GETPID 39
#define SYS_WAITPID 40
#define SYS_EXIT 60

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

void _start(void)
{
    char buf[8];
    long pid = sc(SYS_GETPID, 0, 0, 0);
    if (pid == 1) {
        /* Slot 0 = cap channel (SEND), slot 1 = reply channel (SEND|RECV). */
        long sent = cap_send(0, 1);
        long n = ipc_recv(1, buf, 4);
        int ok = sent == 0 && n == 4 && buf[0] == 'p' && buf[1] == 'o';

        /* A fork child inherits the parent's flow capability table. */
        long child = sc(SYS_FORK, 0, 0, 0);
        if (child == 0) {
            long kid = ipc_send(1, "kid!", 4);
            sc(SYS_EXIT, kid == 4 ? 0 : 1, 0, 0);
            for (;;) {
            }
        }
        int status = -1;
        long w = child > 0
                     ? sc(SYS_WAITPID, child, (long)&status, 0)
                     : -1;
        int child_ok = child > 0 && w == child && (status & 0x7F) == 0 &&
                       ((status >> 8) & 0xFF) == 0;
        if (child_ok) {
            n = ipc_recv(1, buf, 4);
            child_ok = n == 4 && buf[0] == 'k' && buf[1] == 'i' &&
                       buf[2] == 'd' && buf[3] == '!';
        }
        ok = ok && child_ok;

        /* Exec preserves the Flow and therefore the installed capabilities. */
        child = sc(SYS_FORK, 0, 0, 0);
        if (child == 0) {
            static const char image[] = "capexec.elf";
            sc(SYS_EXEC, (long)image, (long)(sizeof(image) - 1), 0);
            sc(SYS_EXIT, 111, 0, 0);
            for (;;) {
            }
        }
        status = -1;
        w = child > 0 ? sc(SYS_WAITPID, child, (long)&status, 0) : -1;
        child_ok = child > 0 && w == child && (status & 0x7F) == 0 &&
                   ((status >> 8) & 0xFF) == 0;
        if (child_ok) {
            n = ipc_recv(1, buf, 4);
            child_ok = n == 4 && buf[0] == 'e' && buf[1] == 'x' &&
                       buf[2] == 'e' && buf[3] == '!';
        }
        ok = ok && child_ok;

        print(ok ? "[cap] p1 OK\n" : "[cap] p1 FAIL\n");
        sc(SYS_EXIT, ok ? 0 : 1, 0, 0);
    } else if (pid == 2) {
        /* This process was launched without a namespace cap, so path
         * helpers must fail even for an existing initrd file. */
        static const char path[] = "hello.txt";
        long fd = sc(SYS_OPEN, (long)path, 1, (long)(sizeof(path) - 1));
        int ok = fd < 0;

        /* Slot 0 = cap channel (RECV); the reply SEND cap arrives by transfer. */
        long cap = cap_recv(0);
        if (cap >= 0) {
            ok = ok && ipc_send((int)cap, "pong", 4) == 4;
        } else {
            ok = 0;
        }
        print(ok ? "[cap] p2 OK\n" : "[cap] p2 FAIL\n");
        sc(SYS_EXIT, ok ? 0 : 1, 0, 0);
    } else {
        print("[cap] unknown pid\n");
        sc(SYS_EXIT, 1, 0, 0);
    }
    for (;;) {
    }
}
