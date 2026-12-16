/* Cross-architecture native ABI v1.0 per-syscall conformance probe.
 *
 * Runs the canonical FINTE_NATIVE_SYSCALL_MATRIX on x86_64 and arm64 through
 * finte_proc_abi_test(), exercising every published syscall number with a
 * deterministic safe probe and checking success/error/cleanup behavior. */
#include <finte_abi.h>
#include "syscall.h"
#include "../include/finte/syscall_matrix.h"

typedef struct conform_entry {
    const char *name;
    long nr;
    unsigned arch;
    unsigned probe;
} conform_entry_t;

static const conform_entry_t g_matrix[] = {
#define X(name, num, arch, probe) \
    { #name, (long)(num), (arch), (probe) },
    FINTE_NATIVE_SYSCALL_MATRIX(X)
#undef X
};

static const unsigned g_matrix_count =
    (unsigned)(sizeof(g_matrix) / sizeof(g_matrix[0]));

static long g_fork_cache = -1;
static int g_ep0 = -1;
static int g_ep1 = -1;
static int g_flow_cap = -1;

static void print(const char *s)
{
    long n = 0;
    while (s[n]) {
        n++;
    }
    (void)fuser_syscall6(14, 1, (long)s, n, 0, 0, 0);
}

static void print_uint(unsigned v)
{
    char out[12];
    unsigned n = 0;
    if (v == 0) {
        out[n++] = '0';
    } else {
        char rev[12];
        unsigned r = 0;
        while (v && r < sizeof(rev)) {
            rev[r++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
        while (r > 0) {
            out[n++] = rev[--r];
        }
    }
    out[n] = 0;
    print(out);
}

static int drop_cap(long slot)
{
    return slot >= 0 && slot < 32 &&
           fuser_syscall6(34, slot, 0, 0, 0, 0, 0) == 0;
}

static int fork_subtest(void)
{
    if (g_fork_cache >= 0) {
        return (int)g_fork_cache;
    }
    int ok = 0;
    long pid = fuser_syscall6(9, 0, 0, 0, 0, 0, 0);
    if (pid == 0) {
        (void)fuser_syscall6(60, 0, 0, 0, 0, 0, 0);
        for (;;) {
        }
    }
    if (pid > 0) {
        int status = -1;
        long w = fuser_syscall6(40, pid, (long)&status, 0, 0, 0, 0);
        if (w == pid && (status & 0x7F) == 0 &&
            ((status >> 8) & 0xFF) == 0) {
            long pid2 = fuser_syscall6(9, 0, 0, 0, 0, 0, 0);
            if (pid2 == 0) {
                (void)fuser_syscall6(233, 0, 0, 0, 0, 0, 0);
                for (;;) {
                }
            }
            if (pid2 > 0) {
                status = -1;
                w = fuser_syscall6(40, pid2, (long)&status, 0, 0, 0, 0);
                ok = w == pid2 && (status & 0x7F) == 0 &&
                     ((status >> 8) & 0xFF) == 0;
            }
        }
    }
    g_fork_cache = ok ? 1 : 0;
    return ok;
}

static int custom_probe(long nr)
{
    switch (nr) {
    case 3: /* READ: invalid fd with nonzero length */
        return fuser_syscall6(3, 63, 0, 1, 0, 0, 0) < 0;
    case 5: /* CLOSE: closing an unused fd is a deterministic no-op */
        return fuser_syscall6(5, 63, 0, 0, 0, 0, 0) == 0;
    case 9: /* FORK */
    case 40: /* WAITPID */
    case 60: /* EXIT */
    case 233: /* THREAD_EXIT */
        return fork_subtest();
    case 14: /* WRITE_FD */
    case 242: /* SEND */
        return fuser_syscall6(nr, 63, 0, 1, 0, 0, 0) < 0;
    case 243: /* RECV */
        return fuser_syscall6(243, 63, 0, 1, 0, 0, 0) < 0;
    case 214: { /* CHAN_CREATE: namespace-gated positive install + cleanup */
        long slot = fuser_syscall6(214, 0, 0, 0, 0, 0, 0);
        return slot >= 0 && drop_cap(slot);
    }
    case 218: { /* CHAN_ENDPOINT_CREATE: positive pair retained for CHAN_CLOSE */
        int pair[2] = { -1, -1 };
        long rc = fuser_syscall6(218, 0, 0, 4, (long)pair, 0, 0);
        if (rc != 0 || pair[0] < 0 || pair[1] < 0) {
            return 0;
        }
        g_ep0 = pair[0];
        g_ep1 = pair[1];
        return 1;
    }
    case 219: /* CHAN_CLOSE: close one endpoint, drop both capabilities */
        if (g_ep0 < 0 || g_ep1 < 0) {
            return 0;
        }
        if (fuser_syscall6(219, g_ep0, 0, 0, 0, 0, 0) != 0) {
            return 0;
        }
        int ok = drop_cap(g_ep1) && drop_cap(g_ep0);
        g_ep0 = -1;
        g_ep1 = -1;
        return ok;
    case 221: { /* SERVICE_AUDIT: valid buffer copy */
        unsigned char au[128];
        long rc = fuser_syscall6(221, (long)au, 0, 0, 0, 0, 0);
        return rc == 0;
    }
    case 222: { /* ABI_INFO: valid negotiation and bad-major rejection */
        unsigned long long info[8];
        for (unsigned i = 0; i < 8; i++) {
            info[i] = 0;
        }
        long rc = fuser_syscall6(222, 1, (long)info, 48, 0, 0, 0);
        if (rc != 0 || info[0] != FINTE_ABI_MAGIC) {
            return 0;
        }
        /* abi_major/abi_minor occupy the low/high halves of info[2]. */
        if ((unsigned)info[2] != FINTE_ABI_MAJOR ||
            (unsigned)(info[2] >> 32) != FINTE_ABI_MINOR) {
            return 0;
        }
        return fuser_syscall6(222, 2, (long)info, 48, 0, 0, 0) < 0;
    }
    case 223: { /* FLOW_GROUP_CREATE: positive install + cleanup */
        long slot = fuser_syscall6(223, 0, 0, 0, 0, 0, 0);
        return slot >= 0 && drop_cap(slot);
    }
    case 234: { /* FLOW_SELF_CAP: install READ Flow cap for FLOW_INFO_CAP */
        long slot = fuser_syscall6(234, 1, 0, 0, 0, 0, 0);
        if (slot < 0) {
            return 0;
        }
        g_flow_cap = (int)slot;
        return 1;
    }
    case 235: { /* FLOW_INFO_CAP: valid query + invalid-cap denial + cleanup */
        if (g_flow_cap < 0) {
            return 0;
        }
        unsigned char info[128];
        for (unsigned i = 0; i < sizeof(info); i++) {
            info[i] = 0;
        }
        long rc = fuser_syscall6(235, g_flow_cap, (long)info, 0, 0, 0, 0);
        int ok = rc == 0;
        if (ok) {
            unsigned long long handle = 0;
            for (unsigned i = 0; i < 8; i++) {
                handle |= (unsigned long long)info[i] << (i * 8u);
            }
            ok = handle != 0;
        }
        if (fuser_syscall6(235, 63, (long)info, 0, 0, 0, 0) >= 0) {
            ok = 0;
        }
        if (!drop_cap(g_flow_cap)) {
            ok = 0;
        }
        g_flow_cap = -1;
        return ok;
    }
    case 250: { /* FS_NS_ROOT: valid namespace root copy from app cap 0 */
        char root[128];
        long rc = fuser_syscall6(250, 0, (long)root, sizeof(root), 0, 0, 0);
        return rc >= 0 && root[0] == '/';
    }
    default:
        return 0;
    }
}

static int check_entry(const conform_entry_t *e)
{
    long r = 0;
    switch (e->probe) {
    case FINTE_CONFORM_PROBE_NEG:
        r = fuser_syscall6(e->nr, 63, 0, 0, 0, 0, 0);
        return r < 0;
    case FINTE_CONFORM_PROBE_ZERO:
        r = fuser_syscall6(e->nr, 0, 0, 0, 0, 0, 0);
        return r == 0;
    case FINTE_CONFORM_PROBE_POS:
        r = fuser_syscall6(e->nr, 0, 0, 0, 0, 0, 0);
        return r > 0;
    case FINTE_CONFORM_PROBE_NONNEG:
        r = fuser_syscall6(e->nr, 0, 0, 0, 0, 0, 0);
        return r >= 0;
    case FINTE_CONFORM_PROBE_CUSTOM:
        return custom_probe(e->nr);
    default:
        return 0;
    }
}

static int edge_report(const char *name, int ok)
{
    if (!ok) {
        print("[conform] edge FAIL ");
        print(name);
        print("\n");
    }
    return ok;
}

static int edge_pipe(void)
{
    int fds[2] = { -1, -1 };
    if (fuser_syscall6(21, (long)fds, 0, 0, 0, 0, 0) != 0 ||
        fds[0] < 0 || fds[1] < 0) {
        return edge_report("pipe-valid", 0);
    }
    if (fuser_syscall6(5, fds[0], 0, 0, 0, 0, 0) != 0 ||
        fuser_syscall6(5, fds[1], 0, 0, 0, 0, 0) != 0) {
        return edge_report("pipe-close", 0);
    }
    if (fuser_syscall6(21, 0, 0, 0, 0, 0, 0) >= 0) {
        return edge_report("pipe-bad-out", 0);
    }
    int fds2[2] = { -1, -1 };
    if (fuser_syscall6(21, (long)fds2, 0, 0, 0, 0, 0) != 0 ||
        fds2[0] < 0 || fds2[1] < 0) {
        return edge_report("pipe-after-failure", 0);
    }
    (void)fuser_syscall6(5, fds2[0], 0, 0, 0, 0, 0);
    (void)fuser_syscall6(5, fds2[1], 0, 0, 0, 0, 0);
    return 1;
}

static int edge_io_fault(void)
{
    int fds[2] = { -1, -1 };
    if (fuser_syscall6(21, (long)fds, 0, 0, 0, 0, 0) != 0 ||
        fds[0] < 0 || fds[1] < 0) {
        return edge_report("io-pipe", 0);
    }
    if (fuser_syscall6(14, fds[1], 0x1000, 1, 0, 0, 0) >= 0) {
        return edge_report("write-bad-pointer", 0);
    }
    char data = 'Z';
    if (fuser_syscall6(14, fds[1], (long)&data, 1, 0, 0, 0) != 1) {
        return edge_report("write-valid", 0);
    }
    (void)fuser_syscall6(5, fds[1], 0, 0, 0, 0, 0);
    if (fuser_syscall6(3, fds[0], 0x1000, 1, 0, 0, 0) >= 0) {
        return edge_report("read-bad-pointer", 0);
    }
    char out = 0;
    if (fuser_syscall6(3, fds[0], (long)&out, 1, 0, 0, 0) != 1 ||
        out != 'Z') {
        return edge_report("read-after-fault", 0);
    }
    (void)fuser_syscall6(5, fds[0], 0, 0, 0, 0, 0);
    return 1;
}

static int edge_channel(void)
{
    long ch = fuser_syscall6(214, 0, 0, 0, 0, 0, 0);
    if (ch < 0 || ch >= 32) {
        return edge_report("chan-create", 0);
    }
    unsigned char info[64];
    for (unsigned i = 0; i < sizeof(info); i++) {
        info[i] = 0;
    }
    if (fuser_syscall6(217, ch, (long)info, 0, 0, 0, 0) != 0) {
        return edge_report("chan-info", 0);
    }
    long bogus = ch | 0x10000L;
    if (fuser_syscall6(217, bogus, (long)info, 0, 0, 0, 0) >= 0 ||
        fuser_syscall6(219, bogus, 0, 0, 0, 0, 0) >= 0) {
        return edge_report("chan-wide-cap", 0);
    }
    if (fuser_syscall6(217, ch, (long)info, 0, 0, 0, 0) != 0) {
        return edge_report("chan-still-open", 0);
    }
    unsigned val = 0x12345678u;
    if (fuser_syscall6(210, bogus, (long)&val, 4, 0, 0, 0) >= 0) {
        return edge_report("ipc-send-wide-cap", 0);
    }
    unsigned expect = 0xABCDEF01u;
    if (fuser_syscall6(210, ch, (long)&expect, 4, 0, 0, 0) != 4) {
        return edge_report("ipc-send", 0);
    }
    unsigned got = 0;
    if (fuser_syscall6(211, ch, (long)&got, 4, 0, 0, 0) != 4 ||
        got != expect) {
        return edge_report("ipc-recv", 0);
    }
    expect = 0x55AA55AAu;
    if (fuser_syscall6(210, ch, (long)&expect, 4, 0, 0, 0) != 4 ||
        fuser_syscall6(211, bogus, (long)&got, 4, 0, 0, 0) >= 0 ||
        fuser_syscall6(211, ch, (long)&got, 4, 0, 0, 0) != 4 ||
        got != expect) {
        return edge_report("ipc-recv-wide-cap", 0);
    }
    if (fuser_syscall6(212, bogus, ch, 0x55, 0, 0, 0) >= 0 ||
        fuser_syscall6(212, ch, bogus, 0x55, 0, 0, 0) >= 0) {
        return edge_report("ipc-send-cap-wide", 0);
    }
    for (unsigned i = 0; i < 40; i++) {
        long r = fuser_syscall6(212, ch, ch, 0x100u + i, 0, 0, 0);
        if (r != ch) {
            return edge_report("ipc-send-cap", 0);
        }
        long n = fuser_syscall6(211, ch, (long)&got, 4, 0, 0, 0);
        if (n != 0) {
            return edge_report("ipc-recv-cap-drop", 0);
        }
    }
    if (fuser_syscall6(219, ch, 0, 0, 0, 0, 0) != 0 ||
        fuser_syscall6(34, ch, 0, 0, 0, 0, 0) != 0) {
        return edge_report("chan-close", 0);
    }
    return 1;
}

static int edge_misc(void)
{
    char root[128];
    long n = fuser_syscall6(250, 0, (long)root, sizeof(root), 0, 0, 0);
    if (n < 0 || root[0] != '/') {
        return edge_report("fs-ns-root", 0);
    }
    if (fuser_syscall6(250, 0x10000, (long)root, sizeof(root), 0, 0, 0) >= 0 ||
        fuser_syscall6(250, 0, (long)root, 1, 0, 0, 0) >= 0) {
        return edge_report("fs-ns-root-edge", 0);
    }
    unsigned long long info[8];
    for (unsigned i = 0; i < 8; i++) {
        info[i] = 0;
    }
    if (fuser_syscall6(222, 1, (long)info, 47, 0, 0, 0) >= 0 ||
        fuser_syscall6(222, 1, (long)info, 48, 0x80000, 0, 0) >= 0 ||
        fuser_syscall6(222, 1, 0, 48, 0, 0, 0) >= 0) {
        return edge_report("abi-info-edge", 0);
    }
    if (fuser_syscall6(34, 0x10000, 0, 0, 0, 0, 0) >= 0) {
        return edge_report("cap-drop-wide", 0);
    }
    int pair[2] = { -1, -1 };
    if (fuser_syscall6(218, 0x100, 0, 4, (long)pair, 0, 0) >= 0 ||
        fuser_syscall6(218, 0, 0, 4, 0, 0, 0) >= 0) {
        return edge_report("endpoint-invalid", 0);
    }
    if (fuser_syscall6(214, 0x100000000ull, 0, 0, 0, 0, 0) >= 0 ||
        fuser_syscall6(214, 0, 0x100000004ull, 0, 0, 0, 0) >= 0 ||
        fuser_syscall6(218, 0x100000004ull, 0, 4, (long)pair,
                       0, 0) >= 0 ||
        fuser_syscall6(35, 0, 0x100000000ull, 0, 0, 0, 0) >= 0) {
        return edge_report("rights-width-truncation", 0);
    }
    return 1;
}

static int edge_cases(void)
{
    if (!edge_pipe()) {
        return 0;
    }
    if (!edge_io_fault()) {
        return 0;
    }
    if (!edge_channel()) {
        return 0;
    }
    if (!edge_misc()) {
        return 0;
    }
    return 1;
}

void _start(void)
{
#if defined(__aarch64__)
    const unsigned arch = FINTE_CONFORM_ARCH_ARM64;
    const char *arch_name = "arm64";
#else
    const unsigned arch = FINTE_CONFORM_ARCH_X86_64;
    const char *arch_name = "x86_64";
#endif
    int ok = 1;
    for (unsigned i = 0; i < g_matrix_count; i++) {
        const conform_entry_t *e = &g_matrix[i];
        if ((e->arch & arch) == 0) {
            print("[conform] FAIL unsupported-arch ");
            print(e->name);
            print("\n");
            ok = 0;
            continue;
        }
        if (!check_entry(e)) {
            print("[conform] FAIL ");
            print(e->name);
            print("\n");
            ok = 0;
        }
    }
    if (ok && !edge_cases()) {
        ok = 0;
    }
    if (ok) {
        print("[conform] edges=OK\n");
        print("[conform] matrix=");
        print_uint(g_matrix_count);
        print(" arch=");
        print(arch_name);
        print(" OK\n");
        (void)fuser_syscall6(60, 0, 0, 0, 0, 0, 0);
    } else {
        print("[conform] FAILED\n");
        (void)fuser_syscall6(60, 1, 0, 0, 0, 0, 0);
    }
    for (;;) {
    }
}
