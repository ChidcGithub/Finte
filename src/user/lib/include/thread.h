#ifndef FINTE_USER_THREAD_H
#define FINTE_USER_THREAD_H

#include <stddef.h>
#include <finte_abi.h>

/* Native Thread and Flow control.
 *
 * Threads share their owning Flow's address space and file table but each
 * Thread owns a private 32-slot capability table copied from its creator at
 * creation; drops/installs/changes in one Thread do not affect siblings. A
 * Thread starts with user_arg in the first argument register and never has
 * broader authority than its creator's effective capabilities.
 * thread_create places a small trampoline record just below stack_top (which
 * must be 16-byte aligned and have room below it), calls fn(arg) on the new
 * Thread and exits that Thread with code 0 when fn returns. Use thread_exit()
 * for an explicit per-Thread code. */
typedef void (*finte_thread_fn)(void *arg);

int thread_create(finte_thread_fn fn, void *arg, void *stack_top);
/* Create a Thread whose private capability table copy is restricted to
 * local slots in cap_slots and whose effective rights are limited to
 * cap_rights (FINTE_R_* mask). Restrictions are intersected with the creator's
 * own restrictions, inherited by child Threads, and cannot be widened. */
int thread_create_restricted(finte_thread_fn fn, void *arg, void *stack_top,
                             unsigned cap_slots, unsigned cap_rights);
int thread_join(int tid, int *exit_code);
void thread_exit(int code) __attribute__((noreturn));
/* Cooperative scheduling point for the calling Thread. */
void thread_yield(void);
/* Per-Thread user TLS base (x86_64 IA32_FS_BASE / arm64 TPIDR_EL0). The
 * hardware base is restored by the scheduler on every Thread switch; a new
 * Thread starts with TLS base 0. */
int thread_set_tls(unsigned long long base);
unsigned long long thread_get_tls(void);

/* Flow capabilities and capability-checked lifecycle operations. */
int flow_self_cap(unsigned rights);
int flow_info_cap(int flow_cap, finte_flow_info_t *out);
int flow_suspend_cap(int flow_cap);
int flow_resume_cap(int flow_cap);
int flow_terminate_cap(int flow_cap, int code);

/* Flow Group capabilities (organization only; no authority grant). */
int flow_group_create(void);
int flow_group_add(int group_cap, int flow_cap);
int flow_group_remove(int group_cap, int flow_cap);
int flow_group_count(int group_cap);
int flow_group_suspend(int group_cap);
int flow_group_resume(int group_cap);
int flow_group_terminate(int group_cap, int code);

#endif /* FINTE_USER_THREAD_H */
