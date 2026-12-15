/* Namespace view probe: namespace root is /mnt, so virtual /hello.txt maps
 * to /mnt/hello.txt. Read must succeed; escape and write must be rejected. */
#include "syscall.h"

#define SYS_WRITE 1
#define SYS_READ 3
#define SYS_OPEN 4
#define SYS_CLOSE 5
#define SYS_EXIT 60

static void print(const char *s)
{
    long n = 0;
    while (s[n]) {
        n++;
    }
    fuser_syscall(SYS_WRITE, (long)s, n, 0);
}

void _start(void)
{
    static const char path[] = "/hello.txt";
    static const char escape[] = "/../hello.txt";
    long len = (long)(sizeof(path) - 1);
    int ok = 1;

    long fd = fuser_syscall(SYS_OPEN, (long)path, 1, len);
    if (fd < 0) {
        print("[ns] open FAIL\n");
    }
    ok = ok && fd >= 0;
    if (fd >= 0) {
        char buf[5] = {0};
        long n = fuser_syscall(SYS_READ, fd, (long)buf, 5);
        if (n != 5 || buf[0] != 'h') {
            print("[ns] read FAIL\n");
        }
        ok = ok && n == 5 && buf[0] == 'h' && buf[1] == 'e' &&
             buf[2] == 'l' && buf[3] == 'l' && buf[4] == 'o';
        fuser_syscall(SYS_CLOSE, fd, 0, 0);
        long wf = fuser_syscall(SYS_OPEN, (long)path, 2, len);
        if (wf >= 0) {
            print("[ns] write allowed\n");
        }
        ok = ok && wf < 0;
    }
    long esc = fuser_syscall(SYS_OPEN, (long)escape, 1,
                             (long)(sizeof(escape) - 1));
    if (esc >= 0) {
        print("[ns] escape allowed\n");
    }
    ok = ok && esc < 0;

    print(ok ? "[ns] view OK\n" : "[ns] view FAIL\n");
    fuser_syscall(SYS_EXIT, ok ? 0 : 1, 0, 0);
    for (;;) {
    }
}
