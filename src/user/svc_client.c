/* Service client: exercise register/lookup/unregister on its own channel,
 * then resolve the echo service and its reply channel through the registry. */
#include <service.h>
#include "syscall.h"

#define SYS_WRITE 1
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
    static const char self_name[] = "svc-self";
    static const char req_name[] = "echo";
    static const char rep_name[] = "echo-reply";
    char buf[8];
    int ok = 1;

    long reg = service_register(self_name, 0);
    ok = ok && reg == 0;
    long self_cap = service_lookup(self_name);
    ok = ok && self_cap >= 0;
    long unreg = service_unregister(self_name);
    ok = ok && unreg == 0;
    long gone = service_lookup(self_name);
    ok = ok && gone < 0;

    long req = service_lookup(req_name);
    long rep = service_lookup(rep_name);
    ok = ok && req >= 0 && rep >= 0;
    if (ok) {
        long sent = ipc_send((int)req, "ping", 4);
        long n = ipc_recv((int)rep, buf, 4);
        ok = sent == 4 && n == 4 && buf[0] == 'p' && buf[1] == 'o';
    }
    print(ok ? "[svc] client OK\n" : "[svc] client FAIL\n");
    sc(SYS_EXIT, ok ? 0 : 1, 0, 0);
    for (;;) {
    }
}
