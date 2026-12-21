#include <thread.h>
#include <string.h>
#include "syscall.h"

struct thread_start {
    finte_thread_fn fn;
    void *arg;
};

_Static_assert(sizeof(struct thread_start) == 16u,
               "thread start record must keep 16-byte stack alignment");

static void thread_trampoline(void *raw) __attribute__((noreturn));
static void thread_trampoline(void *raw)
{
    struct thread_start *s = (struct thread_start *)raw;
    finte_thread_fn fn = s->fn;
    void *arg = s->arg;
    fn(arg);
    thread_exit(0);
}

static int thread_create_common(finte_thread_fn fn, void *arg,
                                void *stack_top, unsigned flags,
                                unsigned cap_slots, unsigned cap_rights)
{
    if (!fn || !stack_top) {
        return -1;
    }
    unsigned long top = (unsigned long)stack_top;
    if ((top & 0xFull) != 0 || top < sizeof(struct thread_start)) {
        return -1;
    }
    top -= sizeof(struct thread_start);
    struct thread_start *s = (struct thread_start *)top;
    s->fn = fn;
    s->arg = arg;
    long r = fuser_syscall6(FINTE_SYS_THREAD_CREATE,
                            (long)&thread_trampoline, (long)s, (long)top,
                            (long)flags, (long)cap_slots,
                            (long)cap_rights);
    return r > 0 ? (int)r : -1;
}

int thread_create(finte_thread_fn fn, void *arg, void *stack_top)
{
    return thread_create_common(fn, arg, stack_top, 0, 0, 0);
}

int thread_create_restricted(finte_thread_fn fn, void *arg, void *stack_top,
                             unsigned cap_slots, unsigned cap_rights)
{
    if (cap_rights > FINTE_THREAD_CAP_ALL_RIGHTS) {
        return -1;
    }
    return thread_create_common(fn, arg, stack_top,
                                FINTE_THREAD_CREATE_RESTRICT, cap_slots,
                                cap_rights);
}

int thread_join(int tid, int *exit_code)
{
    if (tid <= 0) {
        return -1;
    }
    long r = fuser_syscall(FINTE_SYS_THREAD_JOIN, tid, (long)exit_code, 0);
    return r < 0 ? -1 : (int)r;
}

void thread_exit(int code)
{
    fuser_syscall(FINTE_SYS_THREAD_EXIT, code, 0, 0);
    for (;;) {
    }
}

void thread_yield(void)
{
    (void)fuser_syscall(FINTE_SYS_YIELD, 0, 0, 0);
}

int thread_set_tls(unsigned long long base)
{
    long r = fuser_syscall(FINTE_SYS_THREAD_SET_TLS, (long)base, 0, 0);
    return r < 0 ? -1 : 0;
}

unsigned long long thread_get_tls(void)
{
    long r = fuser_syscall(FINTE_SYS_THREAD_GET_TLS, 0, 0, 0);
    return r < 0 ? 0ull : (unsigned long long)r;
}

int flow_self_cap(unsigned rights)
{
    long r = fuser_syscall(FINTE_SYS_FLOW_SELF_CAP, (long)rights, 0, 0);
    return r < 0 ? -1 : (int)r;
}

int flow_info_cap(int flow_cap, finte_flow_info_t *out)
{
    if (!out) {
        return -1;
    }
    long r = fuser_syscall(FINTE_SYS_FLOW_INFO_CAP, flow_cap, (long)out, 0);
    return r < 0 ? -1 : 0;
}

int flow_suspend_cap(int flow_cap)
{
    long r = fuser_syscall(FINTE_SYS_FLOW_SUSPEND_CAP, flow_cap, 0, 0);
    return r < 0 ? -1 : 0;
}

int flow_resume_cap(int flow_cap)
{
    long r = fuser_syscall(FINTE_SYS_FLOW_RESUME_CAP, flow_cap, 0, 0);
    return r < 0 ? -1 : 0;
}

int flow_terminate_cap(int flow_cap, int code)
{
    long r = fuser_syscall(FINTE_SYS_FLOW_TERMINATE_CAP, flow_cap, code, 0);
    return r < 0 ? -1 : 0;
}

int flow_group_create(void)
{
    long r = fuser_syscall(FINTE_SYS_FLOW_GROUP_CREATE, 0, 0, 0);
    return r < 0 ? -1 : (int)r;
}

int flow_group_add(int group_cap, int flow_cap)
{
    long r = fuser_syscall(FINTE_SYS_FLOW_GROUP_ADD, group_cap, flow_cap, 0);
    return r < 0 ? -1 : 0;
}

int flow_group_remove(int group_cap, int flow_cap)
{
    long r = fuser_syscall(FINTE_SYS_FLOW_GROUP_REMOVE, group_cap, flow_cap,
                           0);
    return r < 0 ? -1 : 0;
}

int flow_group_count(int group_cap)
{
    long r = fuser_syscall(FINTE_SYS_FLOW_GROUP_COUNT, group_cap, 0, 0);
    return r < 0 ? -1 : (int)r;
}

int flow_group_suspend(int group_cap)
{
    long r = fuser_syscall(FINTE_SYS_FLOW_GROUP_SUSPEND, group_cap, 0, 0);
    return r < 0 ? -1 : 0;
}

int flow_group_resume(int group_cap)
{
    long r = fuser_syscall(FINTE_SYS_FLOW_GROUP_RESUME, group_cap, 0, 0);
    return r < 0 ? -1 : 0;
}

int flow_group_terminate(int group_cap, int code)
{
    long r = fuser_syscall(FINTE_SYS_FLOW_GROUP_TERMINATE, group_cap, code,
                           0);
    return r < 0 ? -1 : 0;
}
