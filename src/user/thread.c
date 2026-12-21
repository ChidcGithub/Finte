/* Native Thread and Flow-group ring-3 ABI test.
 *
 * Exercises Thread create/join/exit with per-Thread codes, Flow self
 * capabilities and capability-checked lifecycle operations, and Flow Group
 * suspend/resume/terminate over a child Flow whose capability is transferred
 * over a channel. Runs on x86_64 and arm64 through the process ABI suite. */
#include <thread.h>
#include <sync.h>
#include <service.h>
#include <unistd.h>
#include <stdio.h>
#include "syscall.h"

#define STACK_BYTES 16384u

static int g_fail;
static volatile unsigned long long g_tls_main = 0x1111ull;
static volatile unsigned long long g_tls_worker = 0x2222ull;
static volatile int g_tls_worker_ok;
static volatile int g_sig_usr1_count;
static int g_sig_worker_ok;
static int g_cap_ro_slot;
static int g_cap_self_slot;
static volatile int g_cap_nested_ok;
static volatile int g_cap_private_ok;

static void worker_cap_private(void *arg)
{
    (void)arg;
    finte_flow_info_t info;
    int good = flow_info_cap(g_cap_ro_slot, &info) == 0;
    if (good && cap_drop(g_cap_ro_slot) != 0) {
        good = 0;
    }
    if (flow_info_cap(g_cap_ro_slot, &info) >= 0) {
        good = 0;
    }
    int local = flow_self_cap(CAP_RIGHT_READ);
    if (local < 0) {
        good = 0;
    }
    if (local >= 0) {
        (void)cap_drop(local);
    }
    g_cap_private_ok = good;
}

struct cap_worker_arg {
    int ok;
    int nested_ok;
    int ro_slot;
    int self_slot;
    void *nested_stack;
};

static void worker_cap_nested(void *arg)
{
    (void)arg;
    finte_flow_info_t info;
    g_cap_nested_ok =
        flow_info_cap(g_cap_ro_slot, &info) == 0 &&
        flow_info_cap(g_cap_self_slot, &info) < 0;
}

static void worker_cap_slots(void *arg)
{
    struct cap_worker_arg *st = (struct cap_worker_arg *)arg;
    finte_flow_info_t info;
    int good = flow_info_cap(st->ro_slot, &info) == 0 &&
               flow_info_cap(st->self_slot, &info) < 0 &&
               cap_drop(st->self_slot) < 0 &&
               flow_self_cap(CAP_RIGHT_READ) < 0;
    g_cap_nested_ok = 0;
    int tid = thread_create(worker_cap_nested, NULL, st->nested_stack);
    if (tid <= 0) {
        good = 0;
    } else {
        int code = -1;
        if (thread_join(tid, &code) != 0 || code != 0 ||
            !g_cap_nested_ok) {
            good = 0;
        }
    }
    st->ok = good;
    st->nested_ok = g_cap_nested_ok;
}

static void worker_cap_rights(void *arg)
{
    struct cap_worker_arg *st = (struct cap_worker_arg *)arg;
    finte_flow_info_t info;
    int good = flow_info_cap(st->ro_slot, &info) == 0 &&
               flow_info_cap(st->self_slot, &info) == 0;
    char marker = 'X';
    if (fuser_syscall(FINTE_SYS_WRITE, (long)&marker, 1, 0) >= 0) {
        good = 0; /* console WRITE is outside the READ-only ceiling */
    }
    int installed = flow_self_cap(CAP_RIGHT_READ | CAP_RIGHT_CONTROL);
    if (installed < 0 || flow_info_cap(installed, &info) != 0) {
        good = 0;
    }
    if (installed >= 0) {
        (void)cap_drop(installed);
    }
    st->ok = good;
}

#define THREAD_SIGUSR1 10
#define THREAD_SIG_BLOCK 0
#define THREAD_SIG_UNBLOCK 1
#define THREAD_SIG_SETMASK 2

static void sig_restorer(void)
{
    (void)fuser_syscall(FINTE_SYS_SIGRETURN, 0, 0, 0);
}

static void on_usr1(int sig)
{
    (void)sig;
    g_sig_usr1_count++;
}

static void worker_sigmask(void *arg)
{
    int *ok = (int *)arg;
    unsigned long bit = 1ul << THREAD_SIGUSR1;
    long inherited =
        fuser_syscall(FINTE_SYS_SIGPROCMASK, THREAD_SIG_BLOCK, 0, 0);
    if (inherited != (long)bit) {
        *ok = 0;
        return;
    }
    long prev =
        fuser_syscall(FINTE_SYS_SIGPROCMASK, THREAD_SIG_SETMASK, 0, 0);
    if (prev != (long)bit) {
        *ok = 0;
        return;
    }
    long self = fuser_syscall(FINTE_SYS_GETPID, 0, 0, 0);
    if (self <= 0 ||
        fuser_syscall(FINTE_SYS_KILL, self, THREAD_SIGUSR1, 0) != 0) {
        *ok = 0;
        return;
    }
    for (int i = 0; i < 100000 && g_sig_usr1_count == 0; i++) {
        (void)fuser_syscall(FINTE_SYS_YIELD, 0, 0, 0);
    }
    long restored =
        fuser_syscall(FINTE_SYS_SIGPROCMASK, THREAD_SIG_BLOCK, 0, 0);
    if (g_sig_usr1_count != 1 || restored != 0) {
        *ok = 0;
        return;
    }
    *ok = 1;
}

static unsigned long long tls_peek0(void)
{
    unsigned long long v = 0;
#if defined(__aarch64__)
    unsigned long long base = 0;
    __asm__ volatile("mrs %0, tpidr_el0" : "=r"(base) :: "memory");
    if (base) {
        __asm__ volatile("ldr %0, [%1]" : "=r"(v) : "r"(base) : "memory");
    }
#else
    __asm__ volatile("movq %%fs:0, %0" : "=r"(v) :: "memory");
#endif
    return v;
}

static void check(int ok, const char *what)
{
    if (!ok) {
        printf("[thread] FAIL %s\n", what);
        g_fail++;
    }
}

static void *alloc_stack(void)
{
    void *base = mmap(NULL, STACK_BYTES, 3);
    if (!base) {
        return NULL;
    }
    return (char *)base + STACK_BYTES;
}

static void free_stack(void *top)
{
    if (top) {
        (void)munmap((char *)top - STACK_BYTES, STACK_BYTES);
    }
}

static void worker_arg(void *arg)
{
    *(volatile int *)arg = 0x1234;
}

static void worker_exit(void *arg)
{
    *(volatile int *)arg = 7;
    thread_exit(7);
}

static void worker_spin(void *arg)
{
    (void)arg;
    for (;;) {
        (void)fuser_syscall(FINTE_SYS_YIELD, 0, 0, 0);
    }
}

static void worker_fault(void *arg)
{
    (void)arg;
    *(volatile int *)0x1000 = 1;
    for (;;) {
        (void)fuser_syscall(FINTE_SYS_YIELD, 0, 0, 0);
    }
}

static void worker_tls(void *arg)
{
    (void)arg;
    g_tls_worker_ok =
        thread_set_tls((unsigned long long)&g_tls_worker) == 0 &&
        thread_get_tls() == (unsigned long long)&g_tls_worker &&
        tls_peek0() == g_tls_worker;
}

static finte_mutex_t g_sync_mutex;
static volatile unsigned g_sync_counter;
static finte_sem_t g_sync_sem;
static volatile int g_sync_sem_ok;
static finte_mutex_t g_sync_cond_mutex;
static finte_cond_t g_sync_cond;
static volatile int g_sync_cond_ready;
static volatile int g_sync_cond_woken;

static void worker_sync_mutex(void *arg)
{
    (void)arg;
    for (unsigned i = 0; i < 60; i++) {
        finte_mutex_lock(&g_sync_mutex);
        unsigned next = g_sync_counter + 1u;
        g_sync_counter = next;
        finte_mutex_unlock(&g_sync_mutex);
        if ((i & 3u) == 0) {
            thread_yield();
        }
    }
}

static void worker_sync_sem(void *arg)
{
    (void)arg;
    finte_sem_wait(&g_sync_sem);
    g_sync_sem_ok = 1;
}

static void worker_sync_cond(void *arg)
{
    (void)arg;
    finte_mutex_lock(&g_sync_cond_mutex);
    while (!g_sync_cond_ready) {
        finte_cond_wait(&g_sync_cond, &g_sync_cond_mutex);
    }
    g_sync_cond_woken++;
    finte_mutex_unlock(&g_sync_cond_mutex);
}

static int child_send_self(int channel)
{
    int self = flow_self_cap(CAP_RIGHT_READ | CAP_RIGHT_CONTROL |
                             CAP_RIGHT_SIGNAL | CAP_RIGHT_GRANT);
    if (self < 0) {
        return 2;
    }
    if (cap_send(channel, self) < 0) {
        return 3;
    }
    for (;;) {
        (void)fuser_syscall(FINTE_SYS_YIELD, 0, 0, 0);
    }
}

int main(void)
{
    int ok = 1;

    /* Raw syscall validation: null entry and bad stack alignment fail. */
    long bad = fuser_syscall6(FINTE_SYS_THREAD_CREATE, 0, 0, 0, 0, 0, 0);
    check(bad < 0, "reject null entry");
    void *stack1 = alloc_stack();
    check(stack1 != NULL, "map stack1");
    if (stack1) {
        int value = 0;
        int tid = thread_create(worker_arg, &value, stack1);
        check(tid > 0, "create worker");
        int code = -1;
        check(thread_join(tid, &code) == 0 && code == 0,
              "join worker code");
        check(value == 0x1234, "worker shares address space");
        check(thread_join(tid, &code) == 0 && code == 0,
              "join exited worker again");
        check(thread_join(1, &code) < 0, "self join denied");
        check(thread_join(99, &code) < 0, "unknown thread denied");
        check(thread_create(NULL, NULL, stack1) < 0,
              "reject null thread entry");
        free_stack(stack1);
    }

    void *stack2 = alloc_stack();
    check(stack2 != NULL, "map stack2");
    if (stack2) {
        int value = 0;
        int tid = thread_create(worker_exit, &value, stack2);
        check(tid > 0, "create exit worker");
        int code = -1;
        check(thread_join(tid, &code) == 0 && code == 7,
              "join explicit thread exit code");
        check(value == 7, "exit worker ran");
        free_stack(stack2);
    }

    /* Per-Thread TLS base: main and a worker use distinct bases and the
     * scheduler preserves/restores the hardware register across switches. */
    check(thread_set_tls((unsigned long long)&g_tls_main) == 0,
          "set main TLS");
    check(thread_get_tls() == (unsigned long long)&g_tls_main &&
              tls_peek0() == g_tls_main,
          "main TLS active");
    check(thread_set_tls(0x1000ull) < 0, "TLS rejects non-user base");
    void *stack_tls = alloc_stack();
    check(stack_tls != NULL, "map TLS stack");
    if (stack_tls) {
        int tid = thread_create(worker_tls, NULL, stack_tls);
        check(tid > 0, "create TLS worker");
        int code = -1;
        check(thread_join(tid, &code) == 0 && code == 0,
              "join TLS worker");
        check(g_tls_worker_ok == 1, "worker TLS isolated");
        check(thread_get_tls() == (unsigned long long)&g_tls_main &&
                  tls_peek0() == g_tls_main,
              "main TLS restored after thread switch");
        free_stack(stack_tls);
    }

    /* Per-Thread signal masks: a new Thread inherits the creator's mask,
     * changes it independently, and receives pending signals according to
     * its own mask; the creator's mask is restored across scheduling. */
    unsigned long usr1_bit = 1ul << THREAD_SIGUSR1;
    check(fuser_syscall(FINTE_SYS_SIGNAL, THREAD_SIGUSR1, (long)on_usr1,
                        (long)sig_restorer) == 0,
          "install SIGUSR1 handler");
    check(fuser_syscall(FINTE_SYS_SIGPROCMASK, THREAD_SIG_BLOCK,
                        (long)usr1_bit, 0) == 0,
          "main blocks SIGUSR1");
    check(fuser_syscall(FINTE_SYS_SIGPROCMASK, THREAD_SIG_BLOCK, 0, 0) ==
              (long)usr1_bit,
          "main SIGUSR1 mask active");
    void *stack_sig = alloc_stack();
    check(stack_sig != NULL, "map signal stack");
    if (stack_sig) {
        g_sig_worker_ok = 0;
        int tid = thread_create(worker_sigmask, &g_sig_worker_ok,
                                stack_sig);
        check(tid > 0, "create signal-mask worker");
        int code = -1;
        check(thread_join(tid, &code) == 0 && code == 0,
              "join signal-mask worker");
        check(g_sig_worker_ok == 1 && g_sig_usr1_count == 1,
              "worker mask isolated and signal delivered");
        check(fuser_syscall(FINTE_SYS_SIGPROCMASK, THREAD_SIG_BLOCK, 0,
                            0) == (long)usr1_bit,
              "main SIGUSR1 mask preserved");
        free_stack(stack_sig);
    }
    check(fuser_syscall(FINTE_SYS_SIGPROCMASK, THREAD_SIG_UNBLOCK,
                        (long)usr1_bit, 0) == (long)usr1_bit,
          "main unblocks SIGUSR1");
    check(fuser_syscall(FINTE_SYS_SIGPROCMASK, THREAD_SIG_BLOCK, 0, 0) == 0,
          "main mask cleared");

    /* User-space synchronization primitives: atomic mutex, semaphore and
     * condition variable over cooperative Thread yields. */
    finte_mutex_init(&g_sync_mutex);
    check(finte_mutex_trylock(&g_sync_mutex) == 0, "mutex trylock");
    finte_mutex_unlock(&g_sync_mutex);
    g_sync_counter = 0;
    void *sync_stacks[3] = {
        alloc_stack(), alloc_stack(), alloc_stack()
    };
    check(sync_stacks[0] && sync_stacks[1] && sync_stacks[2],
          "map synchronization stacks");
    if (sync_stacks[0] && sync_stacks[1] && sync_stacks[2]) {
        int tids[3] = { -1, -1, -1 };
        for (int i = 0; i < 3; i++) {
            tids[i] = thread_create(worker_sync_mutex, NULL,
                                    sync_stacks[i]);
            check(tids[i] > 0, "create mutex worker");
        }
        for (int i = 0; i < 3; i++) {
            if (tids[i] > 0) {
                int code = -1;
                check(thread_join(tids[i], &code) == 0 && code == 0,
                      "join mutex worker");
            }
        }
        check(g_sync_counter == 3u * 60u, "mutex serializes increments");
        for (int i = 0; i < 3; i++) {
            free_stack(sync_stacks[i]);
        }
    }

    finte_sem_init(&g_sync_sem, 1);
    finte_sem_wait(&g_sync_sem);
    g_sync_sem_ok = 0;
    void *stack_sem = alloc_stack();
    check(stack_sem != NULL, "map semaphore stack");
    if (stack_sem) {
        int tid = thread_create(worker_sync_sem, NULL, stack_sem);
        check(tid > 0, "create semaphore worker");
        for (int i = 0; i < 4; i++) {
            thread_yield();
        }
        check(g_sync_sem_ok == 0, "semaphore worker waits");
        finte_sem_post(&g_sync_sem);
        if (tid > 0) {
            int code = -1;
            check(thread_join(tid, &code) == 0 && code == 0,
                  "join semaphore worker");
        }
        check(g_sync_sem_ok == 1, "semaphore wake");
        free_stack(stack_sem);
    }

    finte_mutex_init(&g_sync_cond_mutex);
    finte_cond_init(&g_sync_cond);
    g_sync_cond_ready = 0;
    g_sync_cond_woken = 0;
    void *stack_c1 = alloc_stack();
    void *stack_c2 = alloc_stack();
    check(stack_c1 && stack_c2, "map condition stacks");
    if (stack_c1 && stack_c2) {
        int c1 = thread_create(worker_sync_cond, NULL, stack_c1);
        int c2 = thread_create(worker_sync_cond, NULL, stack_c2);
        check(c1 > 0 && c2 > 0, "create condition workers");
        for (int i = 0; i < 4; i++) {
            thread_yield();
        }
        check(g_sync_cond_woken == 0, "condition workers wait");
        finte_mutex_lock(&g_sync_cond_mutex);
        g_sync_cond_ready = 1;
        finte_cond_broadcast(&g_sync_cond);
        finte_mutex_unlock(&g_sync_cond_mutex);
        if (c1 > 0) {
            int code = -1;
            check(thread_join(c1, &code) == 0 && code == 0,
                  "join condition worker 1");
        }
        if (c2 > 0) {
            int code = -1;
            check(thread_join(c2, &code) == 0 && code == 0,
                  "join condition worker 2");
        }
        check(g_sync_cond_woken == 2, "condition broadcast wakes all");
        free_stack(stack_c1);
        free_stack(stack_c2);
    }

    int self = flow_self_cap(CAP_RIGHT_READ | CAP_RIGHT_CONTROL |
                             CAP_RIGHT_SIGNAL | CAP_RIGHT_GRANT);
    check(self >= 0, "self flow cap");
    finte_flow_info_t info;
    if (self >= 0) {
        check(flow_info_cap(self, &info) == 0, "flow info");
        check(info.handle != 0, "flow info handle");
        check(info.mode == FINTE_ABI_FLOW_MODE_PARALLEL,
              "native process Flow is parallel");
        check(info.threads == 1 && info.live_threads == 1,
              "flow thread counts after join");
    }
    int ro = flow_self_cap(CAP_RIGHT_READ);
    check(ro >= 0, "read-only self cap");
    if (ro >= 0) {
        check(flow_info_cap(ro, &info) == 0, "read-only flow info");
        check(flow_suspend_cap(ro) < 0, "suspend needs CONTROL right");
    }
    check(flow_self_cap(CAP_RIGHT_WRITE) < 0, "flow cap rejects WRITE");

    /* Per-Thread capability restrictions: slot visibility and rights ceiling
     * are enforced on checks/installs, inherited by nested Threads, and do not
     * widen the main Thread. */
    g_cap_ro_slot = ro;
    g_cap_self_slot = self;
    if (ro >= 0 && self >= 0) {
        void *stack_slots = alloc_stack();
        void *stack_nested = alloc_stack();
        void *stack_rights = alloc_stack();
        check(stack_slots && stack_nested && stack_rights,
              "map capability-test stacks");
        if (stack_slots && stack_nested && stack_rights) {
            check(thread_create_restricted(worker_arg, NULL, stack_rights,
                                           FINTE_THREAD_CAP_ALL_SLOTS,
                                           0x4000u) < 0,
                  "reject invalid capability rights");
            check(fuser_syscall6(
                      FINTE_SYS_THREAD_CREATE, (long)worker_arg, 0,
                      (long)stack_rights,
                      FINTE_THREAD_CREATE_RESTRICT,
                      (long)FINTE_THREAD_CAP_ALL_SLOTS, 0x4000) < 0,
                  "kernel rejects invalid restriction rights");
            struct cap_worker_arg slots = {
                .ok = 0,
                .nested_ok = 0,
                .ro_slot = ro,
                .self_slot = self,
                .nested_stack = stack_nested,
            };
            int tid = thread_create_restricted(
                worker_cap_slots, &slots, stack_slots,
                (unsigned)(1u << ro), CAP_RIGHT_READ);
            check(tid > 0, "create slot-restricted worker");
            int code = -1;
            check(thread_join(tid, &code) == 0 && code == 0,
                  "join slot-restricted worker");
            check(slots.ok == 1,
                  "slot restriction enforced and inherited");
            check(slots.nested_ok == 1,
                  "nested thread inherits slot restriction");
            struct cap_worker_arg rights = {
                .ok = 0,
                .nested_ok = 0,
                .ro_slot = ro,
                .self_slot = self,
                .nested_stack = NULL,
            };
            tid = thread_create_restricted(
                worker_cap_rights, &rights, stack_rights,
                FINTE_THREAD_CAP_ALL_SLOTS, CAP_RIGHT_READ);
            check(tid > 0, "create rights-restricted worker");
            code = -1;
            check(thread_join(tid, &code) == 0 && code == 0,
                  "join rights-restricted worker");
            check(rights.ok == 1,
                  "rights ceiling enforced on checks and installs");
            check(flow_info_cap(self, &info) == 0 &&
                      flow_info_cap(ro, &info) == 0,
                  "main capabilities remain unrestricted");
            void *stack_priv = alloc_stack();
            check(stack_priv != NULL, "map private-table stack");
            if (stack_priv) {
                g_cap_private_ok = 0;
                int ptid = thread_create(worker_cap_private, NULL,
                                         stack_priv);
                check(ptid > 0, "create private-table worker");
                int pcode = -1;
                check(thread_join(ptid, &pcode) == 0 && pcode == 0,
                      "join private-table worker");
                check(g_cap_private_ok == 1 &&
                          flow_info_cap(ro, &info) == 0 &&
                          flow_info_cap(self, &info) == 0,
                      "per-thread capability table isolation");
                free_stack(stack_priv);
            }
        }
        free_stack(stack_slots);
        free_stack(stack_nested);
        free_stack(stack_rights);
    }

    int ch = channel_create();
    check(ch >= 0, "channel create for flow cap transfer");

    /* Flow Group lifecycle over a transferred child Flow capability. */
    if (ch >= 0) {
        long pid = fork();
        if (pid == 0) {
            _exit(child_send_self(ch));
        }
        check(pid > 0, "fork child1");
        if (pid > 0) {
            int child = cap_recv(ch);
            check(child >= 0, "receive child1 flow cap");
            if (child >= 0) {
                int grp = flow_group_create();
                check(grp >= 0, "flow group create");
                if (grp >= 0) {
                    check(flow_group_count(grp) == 0, "empty group count");
                    check(flow_group_add(grp, ro) < 0,
                          "group add needs CONTROL on flow cap");
                    check(flow_group_add(grp, child) == 0,
                          "group add child");
                    check(flow_group_count(grp) == 1, "group count one");
                    check(flow_group_add(grp, child) == 0 &&
                              flow_group_count(grp) == 1,
                          "group add idempotent");
                    finte_flow_info_t ci;
                    check(flow_group_suspend(grp) == 0, "group suspend");
                    check(flow_info_cap(child, &ci) == 0 &&
                              ci.state == FINTE_ABI_FLOW_STATE_SUSPENDED,
                          "child suspended");
                    check(flow_group_resume(grp) == 0, "group resume");
                    check(flow_group_terminate(grp, 42) == 0,
                          "group terminate");
                    int status = -1;
                    long w = waitpid((int)pid, &status, 0);
                    check(w == pid && ((status >> 8) & 0xFF) == 42,
                          "group terminate exit code");
                    check(flow_group_remove(grp, child) == 0,
                          "group remove dead member");
                    check(flow_group_count(grp) == 0,
                          "group count after remove");
                    check(flow_group_remove(grp, child) < 0,
                          "group remove missing member");
                    check(flow_group_suspend(child) < 0,
                          "group op rejects non-group cap");
                    (void)cap_drop(grp);
                }
                (void)cap_drop(child);
            }
        }

        /* Direct capability-checked Flow suspend/resume/terminate. */
        long pid2 = fork();
        if (pid2 == 0) {
            _exit(child_send_self(ch));
        }
        check(pid2 > 0, "fork child2");
        if (pid2 > 0) {
            int child2 = cap_recv(ch);
            check(child2 >= 0, "receive child2 flow cap");
            if (child2 >= 0) {
                finte_flow_info_t ci;
                check(flow_suspend_cap(child2) == 0, "flow suspend cap");
                check(flow_info_cap(child2, &ci) == 0 &&
                          ci.state == FINTE_ABI_FLOW_STATE_SUSPENDED,
                      "child2 suspended");
                check(flow_resume_cap(child2) == 0, "flow resume cap");
                check(flow_resume_cap(child2) < 0,
                      "resume non-suspended flow denied");
                check(flow_terminate_cap(child2, 77) == 0,
                      "flow terminate cap");
                int status2 = -1;
                long w2 = waitpid((int)pid2, &status2, 0);
                check(w2 == pid2 && ((status2 >> 8) & 0xFF) == 77,
                      "flow terminate exit code");
                (void)cap_drop(child2);
            }
        }

        /* Process exit from the primary Thread terminates sibling Threads. */
        long pid3 = fork();
        if (pid3 == 0) {
            void *st = alloc_stack();
            if (!st) {
                _exit(10);
            }
            if (thread_create(worker_spin, NULL, st) < 0) {
                _exit(11);
            }
            _exit(55);
        }
        check(pid3 > 0, "fork child3");
        if (pid3 > 0) {
            int st3 = -1;
            long w3 = waitpid((int)pid3, &st3, 0);
            check(w3 == pid3 && ((st3 >> 8) & 0xFF) == 55,
                  "process exit cancels sibling thread");
        }

        /* Fatal fault in a secondary Thread terminates the whole Flow. */
        long pid4 = fork();
        if (pid4 == 0) {
            void *st = alloc_stack();
            if (!st) {
                _exit(12);
            }
            if (thread_create(worker_fault, NULL, st) < 0) {
                _exit(13);
            }
            for (;;) {
                (void)fuser_syscall(FINTE_SYS_YIELD, 0, 0, 0);
            }
        }
        check(pid4 > 0, "fork child4");
        if (pid4 > 0) {
            int st4 = 0;
            long w4 = waitpid((int)pid4, &st4, 0);
            check(w4 == pid4 && st4 == -1,
                  "thread fault terminates process");
        }
        (void)cap_drop(ch);
    }
    if (ro >= 0) {
        (void)cap_drop(ro);
    }
    if (self >= 0) {
        (void)cap_drop(self);
    }
    ok = g_fail == 0;
    printf("[thread] %s\n", ok ? "OK" : "FAIL");
    return ok ? 0 : 1;
}
