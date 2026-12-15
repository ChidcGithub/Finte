/* Native Thread and Flow-group ring-3 ABI test.
 *
 * Exercises Thread create/join/exit with per-Thread codes, Flow self
 * capabilities and capability-checked lifecycle operations, and Flow Group
 * suspend/resume/terminate over a child Flow whose capability is transferred
 * over a channel. Runs on x86_64 and arm64 through the process ABI suite. */
#include <thread.h>
#include <service.h>
#include <unistd.h>
#include <stdio.h>
#include "syscall.h"

#define STACK_BYTES 16384u

static int g_fail;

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
