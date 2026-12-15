#include "finte/object.h"
#include "finte/process.h"
#include "internal.h"

#define FINTE_FLOW_STACK (32u * 1024u)

static uint32_t g_next_cpu;

static fthread_t *thread_alloc(fflow_t *f)
{
    uint32_t start = f->slot % FINTE_MAX_THREADS;
    for (uint32_t k = 0; k < FINTE_MAX_THREADS; k++) {
        uint32_t i = (start + k) % FINTE_MAX_THREADS;
        fthread_t *t = &finte_core.threads[i];
        if (t->in_use) {
            continue;
        }
        finte_memset(t, 0, sizeof(*t));
        t->in_use = 1;
        t->state = FINTE_THREAD_CREATED;
        t->slot = (uint16_t)i;
        t->flow = f;
        t->priority = 0;
        t->quantum = FINTE_FUEL_QUANTUM;
        t->cap_slots = FINTE_CAP_SLOTS_ALL;
        t->cap_rights = FINTE_R_ALL;
        t->fs_req_cap = -1;
        t->fs_rep_cap = -1;
        uint32_t ncpu = hal_cpu_count();
        if (ncpu == 0) {
            ncpu = 1;
        }
        t->cpu = (g_next_cpu++) % ncpu;
        return t;
    }
    return NULL;
}

static fthread_t *flow_current_thread(fflow_t *f)
{
    fthread_t *t = finte_thread_current();
    if (t && t->in_use && t->flow == f) {
        return t;
    }
    return f ? f->thread : NULL;
}

static void flow_update_primary(fflow_t *f)
{
    f->thread = NULL;
    for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
        if (f->threads[i] && f->threads[i]->state != FINTE_THREAD_DEAD) {
            f->thread = f->threads[i];
            return;
        }
    }
}

void finte_flow_refresh_state(fflow_t *f)
{
    if (!f || !f->in_use) {
        return;
    }
    if (!f->started) {
        if (f->state != FINTE_FLOW_DEAD) {
            f->state = FINTE_FLOW_CREATED;
        }
        return;
    }
    if (f->terminating) {
        f->state = FINTE_FLOW_TERMINATING;
        return;
    }
    if (f->suspended) {
        f->state = FINTE_FLOW_SUSPENDED;
        return;
    }
    if (f->live_threads == 0) {
        f->state = FINTE_FLOW_DEAD;
        return;
    }
    int running = 0, ready = 0, blocked = 0, sleeping = 0, throttled = 0;
    int suspended = 0;
    for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
        fthread_t *t = f->threads[i];
        if (!t) {
            continue;
        }
        switch (t->state) {
        case FINTE_THREAD_RUNNING:
            running++;
            break;
        case FINTE_THREAD_READY:
            ready++;
            break;
        case FINTE_THREAD_BLOCKED:
            blocked++;
            break;
        case FINTE_THREAD_SLEEPING:
            sleeping++;
            break;
        case FINTE_THREAD_THROTTLED:
            throttled++;
            break;
        case FINTE_THREAD_SUSPENDED:
            suspended++;
            break;
        default:
            break;
        }
    }
    if (running || f->running_threads) {
        f->state = FINTE_FLOW_RUNNING;
    } else if (ready) {
        f->state = FINTE_FLOW_READY;
    } else if (blocked) {
        f->state = FINTE_FLOW_BLOCKED;
    } else if (sleeping) {
        f->state = FINTE_FLOW_SLEEPING;
    } else if (throttled) {
        f->state = FINTE_FLOW_THROTTLED;
    } else if (suspended) {
        f->state = FINTE_FLOW_SUSPENDED;
    } else {
        f->state = FINTE_FLOW_READY;
    }
}

void finte_thread_release(fthread_t *t)
{
    if (!t || !t->in_use) {
        return;
    }
    if (t->flow && t->flow->persona == FINTE_PERSONA_LINUX) {
        finte_linux_futex_reap_thread(t);
    }
    finte_cap_clear_thread(t);
    if (t->release_space) {
        finte_as_unref(t->release_space);
        t->release_space = NULL;
    }
    if (t->ctx) {
        hal_ctx_destroy(t->ctx);
        t->ctx = NULL;
    }
    if (t->sig_frame) {
        hal_pages_free(t->sig_frame, 4096);
        t->sig_frame = NULL;
    }
    finte_memset(t, 0, sizeof(*t));
    t->state = FINTE_THREAD_FREE;
}

static void thread_entry_trampoline(void *arg)
{
    fthread_t *t = (fthread_t *)arg;
    fflow_t *f = t ? t->flow : NULL;
    if (!f || !t) {
        hal_panic("thread entry without flow");
    }
    /* The scheduler marks the Thread/Flow RUNNING before switching in. Do
     * not touch Flow state here: a concurrent terminate/suspend request must
     * never be overwritten by a newly scheduled Thread. */
    if (t->entry) {
        t->entry(f, t->arg);
    } else if (f->prog && f->prog->entry) {
        f->prog->entry(f);
    }
    finte_flow_exit(f, 0);
}

static void flow_serial_unlink_locked(fflow_t *f, fthread_t *t)
{
    if (!f || !t) {
        return;
    }
    fthread_t **pp = &f->serial_head;
    while (*pp) {
        if (*pp == t) {
            *pp = t->serial_next;
            break;
        }
        pp = &(*pp)->serial_next;
    }
    t->serial_next = NULL;
    t->serial_queued = 0;
    if (f->serial_tail == t) {
        f->serial_tail = NULL;
        for (fthread_t *it = f->serial_head; it; it = it->serial_next) {
            f->serial_tail = it;
        }
    }
    if (f->serial_scheduled == t) {
        f->serial_scheduled = NULL;
    }
}

static void flow_thread_unlink_locked(fflow_t *f, fthread_t *t)
{
    for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
        if (f->threads[i] == t) {
            f->threads[i] = NULL;
            break;
        }
    }
    if (f->thread_count) {
        f->thread_count--;
    }
    flow_serial_unlink_locked(f, t);
    flow_update_primary(f);
}

/* Per-Thread Linux exit cleanup: clear CLONE_CHILD_CLEARTID and wake futex
 * waiters, then account the Thread against the shared process thread group.
 * The flow remains alive while sibling Threads exist. */
static void linux_thread_dead_locked(fflow_t *f, fthread_t *t, fproc_t *p)
{
    if (!f || !p) {
        return;
    }
    if (t && t->clear_child_tid) {
        uint64_t addr = t->clear_child_tid;
        uint32_t zero = 0;
        t->clear_child_tid = 0;
        (void)finte_user_copy_out(f, addr, &zero, sizeof(zero));
        finte_linux_futex_wake_addr(p, addr);
    }
    if (p->thread_count) {
        __atomic_sub_fetch(&p->thread_count, 1, __ATOMIC_SEQ_CST);
    }
}

/* Last Linux Thread of the Flow is gone: release process-level resources and
 * notify the parent. */
static void linux_process_exit_locked(fflow_t *f, fproc_t *p, int code)
{
    if (!f || !p) {
        return;
    }
    if (f == p->flow) {
        p->flow = NULL;
    }
    f->user = NULL;
    p->space = NULL;
    p->exit_code = (uint32_t)code;
    finte_proc_on_exit(p);
    if (p->parent && p->parent->flow) {
        p->parent->sigs[FPROC_SIGCHLD].pending = 1;
        if (p->parent->flow->thread) {
            finte_sched_wake_thread(p->parent->flow->thread);
        }
    }
}

static void flow_wake_waiters_locked(fflow_t *f)
{
    fthread_t *w = f->waiters;
    f->waiters = NULL;
    while (w) {
        fthread_t *next = w->wait_next;
        w->wait_next = NULL;
        w->wait_flow = NULL;
        w->wait_chan = NULL;
        w->wait_send = 0;
        finte_sched_wake_thread(w);
        w = next;
    }
}

static void flow_finalize_locked(fflow_t *f, fthread_t *last, int code)
{
    f->state = FINTE_FLOW_DEAD;
    f->exit_code = (uint32_t)code;
    /* Release the address space after switching away from this Thread. */
    if (f->space && last) {
        last->release_space = f->space;
        f->space = NULL;
    }
    if (f->user && f->persona == FINTE_PERSONA_LINUX) {
        linux_process_exit_locked(f, (fproc_t *)f->user, code);
    } else if (f->user) {
        fproc_t *p = (fproc_t *)f->user;
        p->space = NULL;
        p->flow = NULL;
        p->exit_code = (uint32_t)code;
        f->user = NULL;
        finte_proc_on_exit(p);
        if (p->parent && p->parent->flow) {
            p->parent->sigs[FPROC_SIGCHLD].pending = 1;
            if (p->parent->flow->thread) {
                finte_sched_wake_thread(p->parent->flow->thread);
            }
        }
    }
    flow_wake_waiters_locked(f);
    if (last) {
        finte_cap_clear_thread(last);
    }
    finte_cap_drop_all(f);
    f->serial_scheduled = NULL;
    f->serial_head = NULL;
    f->serial_tail = NULL;
    f->thread = NULL;
    finte_core.stats.flows_finished++;
}

static void flow_thread_dead_locked(fflow_t *f, fthread_t *t, int code)
{
    if (!f || !t) {
        return;
    }
    if (f->user && f->persona == FINTE_PERSONA_LINUX) {
        linux_thread_dead_locked(f, t, (fproc_t *)f->user);
    }
    if (t->id < FINTE_MAX_FLOW_THREADS) {
        f->thread_done_mask |= (uint8_t)(1u << t->id);
        f->thread_exit_code[t->id] = code;
    }
    t->state = FINTE_THREAD_DEAD;
    if (t->started) {
        t->started = 0;
        if (f->live_threads) {
            f->live_threads--;
        }
    }
    if (f->thread == t) {
        f->thread = NULL;
    }
    flow_thread_unlink_locked(f, t);
    if (f->live_threads == 0) {
        flow_finalize_locked(f, t, code);
    } else {
        finte_flow_refresh_state(f);
    }
}

void finte_flow_thread_terminated(fthread_t *t, int code)
{
    if (!t || !t->in_use || !t->flow) {
        return;
    }
    fflow_t *f = t->flow;
    finte_core_lock();
    int live = 0;
    for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
        if (f->threads[i] == t) {
            live = 1;
            break;
        }
    }
    if (live) {
        flow_thread_dead_locked(f, t, code);
    }
    finte_core_unlock();
}

fhandle_t finte_flow_create_mode(const char *name, const fprogram_t *prog,
                                 uint32_t fuel, uint8_t persona, uint8_t mode)
{
    if (mode != FINTE_FLOW_MODE_SERIAL && mode != FINTE_FLOW_MODE_PARALLEL) {
        return FINTE_HANDLE_NONE;
    }
    fcpu_t *cpu0 = hal_cpu_self();
    uint32_t start = cpu0->flow_hint % FINTE_MAX_FLOWS;
    for (uint32_t k = 0; k < FINTE_MAX_FLOWS; k++) {
        uint32_t i = (start + k) % FINTE_MAX_FLOWS;
        fflow_t *f = &finte_core.flows[i];
        if (f->in_use) {
            continue;
        }
        fhandle_t h = finte_node_alloc(FINTE_NODE_FLOW, i, 0);
        if (!h) {
            return FINTE_HANDLE_NONE;
        }
        finte_memset(f, 0, sizeof(*f));
        f->in_use = 1;
        f->state = FINTE_FLOW_CREATED;
        f->slot = (uint16_t)i;
        f->self = h;
        f->prog = prog;
        f->persona = persona;
        f->mode = mode;
        f->fuel_max = fuel ? fuel : 1024;
        f->fuel = f->fuel_max;
        f->next_thread_id = 1;
        for (uint32_t ti = 0; ti < FINTE_MAX_FLOW_THREADS; ti++) {
            f->thread_exit_code[ti] = 0;
        }
        fthread_t *primary = thread_alloc(f);
        if (!primary) {
            finte_node_unref(h);
            return FINTE_HANDLE_NONE;
        }
        primary->id = 0;
        primary->entry = NULL;
        primary->arg = NULL;
        f->thread = primary;
        f->threads[0] = primary;
        f->thread_count = 1;
        f->next_thread_id = 1;
        finte_strlcpy(f->name,
                      name ? name : (prog && prog->name ? prog->name : "flow"),
                      sizeof(f->name));
        for (int c = 0; c < FINTE_MAX_CAPS; c++) {
            f->linux.fd_cap[c] = -1;
        }
        cpu0->flow_hint = (i + 1u) % FINTE_MAX_FLOWS;
        return h;
    }
    return FINTE_HANDLE_NONE;
}

fhandle_t finte_flow_create(const char *name, const fprogram_t *prog,
                            uint32_t fuel, uint8_t persona)
{
    return finte_flow_create_mode(name, prog, fuel, persona,
                                  FINTE_FLOW_MODE_SERIAL);
}

static fret_t flow_start_thread_locked(fflow_t *f, fthread_t *t)
{
    if (!f || !t || t->state != FINTE_THREAD_CREATED) {
        return finte_ret(FINTE_ERR_STATE, 0);
    }
    if (!t->ctx) {
        t->ctx = hal_ctx_create(thread_entry_trampoline, t,
                                FINTE_FLOW_STACK);
        if (t->ctx) {
            t->ctx->fs_base = t->initial_fs_base;
        }
    }
    if (!t->ctx) {
        return finte_ret(FINTE_ERR_NOMEM, 0);
    }
    if (f->space) {
        t->ctx->addr_space = finte_as_root(f->space);
    }
    finte_node_ref(f->self);
    t->started = 1;
    f->live_threads++;
    if (t->id < FINTE_MAX_FLOW_THREADS) {
        f->thread_started_mask |= (uint8_t)(1u << t->id);
        f->thread_done_mask &= (uint8_t)~(1u << t->id);
    }
    if (f->terminating) {
        t->state = FINTE_THREAD_TERMINATING;
    } else if (f->suspended) {
        t->state = FINTE_THREAD_SUSPENDED;
        t->suspended_ready = 1;
    } else {
        t->state = FINTE_THREAD_READY;
    }
    return finte_ret_ok(0);
}

fret_t finte_flow_start(fhandle_t flow)
{
    fflow_t *f = finte_flow_lookup(flow);
    if (!f) {
        return finte_ret(FINTE_ERR_NOENT, 0);
    }
    if (f->started || f->state == FINTE_FLOW_DEAD ||
        f->state == FINTE_FLOW_FREE) {
        return finte_ret(FINTE_ERR_STATE, 0);
    }
    finte_core_lock();
    if (f->started || f->state == FINTE_FLOW_DEAD ||
        f->state == FINTE_FLOW_FREE) {
        finte_core_unlock();
        return finte_ret(FINTE_ERR_STATE, 0);
    }
    if (f->terminating) {
        finte_core_unlock();
        return finte_ret(FINTE_ERR_STATE, 0);
    }
    f->started = 1;
    for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
        fthread_t *t = f->threads[i];
        if (!t || t->state != FINTE_THREAD_CREATED) {
            continue;
        }
        fret_t r = flow_start_thread_locked(f, t);
        if (finte_failed(r)) {
            /* Roll back any Threads started earlier in this call. */
            for (uint32_t j = 0; j < FINTE_MAX_FLOW_THREADS; j++) {
                fthread_t *u = f->threads[j];
                if (!u || !u->started) {
                    continue;
                }
                u->started = 0;
                u->state = FINTE_THREAD_CREATED;
                u->suspended_ready = 0;
                if (u->id < FINTE_MAX_FLOW_THREADS) {
                    f->thread_started_mask &=
                        (uint8_t)~(1u << u->id);
                }
                if (f->live_threads) {
                    f->live_threads--;
                }
                finte_node_unref(f->self);
            }
            f->started = 0;
            f->state = FINTE_FLOW_CREATED;
            finte_core_unlock();
            return r;
        }
    }
    finte_core.stats.flows_started++;
    finte_flow_refresh_state(f);
    fthread_t *start[FINTE_MAX_FLOW_THREADS];
    uint32_t nstart = 0;
    for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
        fthread_t *t = f->threads[i];
        if (t && t->state == FINTE_THREAD_READY) {
            start[nstart++] = t;
        }
    }
    finte_core_unlock();
    for (uint32_t i = 0; i < nstart; i++) {
        finte_sched_enqueue_thread(start[i]);
    }
    return finte_ret_ok(0);
}

static fret_t flow_thread_create_impl(fhandle_t flow, const char *name,
                                      fthread_entry_t entry, void *arg,
                                      uint32_t priority, uint32_t cpu,
                                      int user_thread, uint64_t user_entry,
                                      uint64_t user_arg, uint64_t user_stack,
                                      uint32_t sig_mask, uint32_t cap_slots,
                                      uint32_t cap_rights, fthread_init_t init,
                                      void *init_arg, uint32_t *out_id)
{
    (void)name;
    if (!entry) {
        return finte_ret(FINTE_ERR_INVAL, 0);
    }
    fflow_t *f = finte_flow_lookup(flow);
    if (!f) {
        return finte_ret(FINTE_ERR_NOENT, 0);
    }
    finte_core_lock();
    if (f->terminating || f->state == FINTE_FLOW_DEAD) {
        finte_core_unlock();
        return finte_ret(FINTE_ERR_STATE, 0);
    }
    if (f->thread_count >= FINTE_MAX_FLOW_THREADS) {
        finte_core_unlock();
        return finte_ret(FINTE_ERR_LIMIT, 0);
    }
    uint32_t slot = FINTE_MAX_FLOW_THREADS;
    for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
        if (!f->threads[i]) {
            slot = i;
            break;
        }
    }
    if (slot >= FINTE_MAX_FLOW_THREADS) {
        finte_core_unlock();
        return finte_ret(FINTE_ERR_LIMIT, 0);
    }
    int id = -1;
    for (int cand = 0; cand < FINTE_MAX_FLOW_THREADS; cand++) {
        int used = 0;
        for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
            if (f->threads[i] && f->threads[i]->id == (uint32_t)cand) {
                used = 1;
                break;
            }
        }
        if (!used) {
            id = cand;
            break;
        }
    }
    if (id < 0) {
        finte_core_unlock();
        return finte_ret(FINTE_ERR_LIMIT, 0);
    }
    fthread_t *creator = finte_cap_target_thread(f);
    fthread_t *t = thread_alloc(f);
    if (!t) {
        finte_core_unlock();
        return finte_ret(FINTE_ERR_NOMEM, 0);
    }
    t->id = (uint32_t)id;
    t->entry = entry;
    t->arg = arg;
    if (creator) {
        (void)finte_cap_copy_thread(t, creator);
        t->cap_slots = cap_slots & creator->cap_slots;
        t->cap_rights = (cap_rights & creator->cap_rights) & FINTE_R_ALL;
        t->fs_bound = creator->fs_bound;
        t->fs_req_cap = creator->fs_req_cap;
        t->fs_rep_cap = creator->fs_rep_cap;
    } else {
        t->cap_slots = cap_slots & FINTE_CAP_SLOTS_ALL;
        t->cap_rights = cap_rights & FINTE_R_ALL;
    }
    if (user_thread) {
        t->user_entry = user_entry;
        t->user_arg = user_arg;
        t->user_stack = user_stack;
        t->sig_blocked = sig_mask;
    }
    if (init) {
        init(t, creator, init_arg);
    }
    if (priority < 2) {
        t->priority = priority;
    }
    uint32_t ncpu = hal_cpu_count();
    if (ncpu == 0) {
        ncpu = 1;
    }
    t->cpu = cpu < ncpu ? cpu : t->cpu;
    f->threads[slot] = t;
    f->thread_count++;
    if (f->thread_count == 1) {
        f->thread = t;
    }
    f->thread_done_mask &= (uint8_t)~(1u << id);
    f->thread_exit_code[id] = 0;
    if (f->started) {
        fret_t r = flow_start_thread_locked(f, t);
        if (finte_failed(r)) {
            flow_thread_unlink_locked(f, t);
            finte_thread_release(t);
            finte_core_unlock();
            return r;
        }
        finte_flow_refresh_state(f);
    }
    if (out_id) {
        *out_id = (uint32_t)id + 1u;
    }
    int enqueue = f->started && t->state == FINTE_THREAD_READY;
    finte_core_unlock();
    if (enqueue) {
        finte_sched_enqueue_thread(t);
    }
    return finte_ret_ok((uint64_t)id + 1u);
}

fret_t finte_flow_thread_create(fhandle_t flow, const char *name,
                                fthread_entry_t entry, void *arg,
                                uint32_t priority, uint32_t cpu,
                                uint32_t *out_id)
{
    return flow_thread_create_impl(flow, name, entry, arg, priority, cpu, 0,
                                   0, 0, 0, 0, FINTE_CAP_SLOTS_ALL,
                                   FINTE_R_ALL, NULL, NULL, out_id);
}

fret_t finte_flow_thread_create_restricted(fhandle_t flow, const char *name,
                                           fthread_entry_t entry, void *arg,
                                           uint32_t priority, uint32_t cpu,
                                           uint32_t cap_slots,
                                           uint32_t cap_rights,
                                           uint32_t *out_id)
{
    if ((cap_rights & ~FINTE_R_ALL) != 0) {
        return finte_ret(FINTE_ERR_INVAL, 0);
    }
    return flow_thread_create_impl(flow, name, entry, arg, priority, cpu, 0,
                                   0, 0, 0, 0, cap_slots, cap_rights, NULL,
                                   NULL, out_id);
}

fret_t finte_flow_thread_create_user(fhandle_t flow, fthread_entry_t entry,
                                     uint64_t user_entry, uint64_t user_arg,
                                     uint64_t user_stack, uint32_t priority,
                                     uint32_t cpu, uint32_t sig_mask,
                                     uint32_t cap_slots, uint32_t cap_rights,
                                     uint32_t *out_id)
{
    return flow_thread_create_impl(flow, "user-thread", entry, NULL, priority,
                                   cpu, 1, user_entry, user_arg, user_stack,
                                   sig_mask, cap_slots, cap_rights, NULL,
                                   NULL, out_id);
}

fret_t finte_flow_thread_create_init(fhandle_t flow, const char *name,
                                     fthread_entry_t entry, void *arg,
                                     uint32_t priority, uint32_t cpu,
                                     fthread_init_t init, void *init_arg,
                                     uint32_t *out_id)
{
    return flow_thread_create_impl(flow, name, entry, arg, priority, cpu, 0,
                                   0, 0, 0, 0, FINTE_CAP_SLOTS_ALL,
                                   FINTE_R_ALL, init, init_arg, out_id);
}

fret_t finte_flow_thread_join(fhandle_t flow, uint32_t thread_id,
                              int *exit_code)
{
    fflow_t *f = finte_flow_lookup(flow);
    if (!f || thread_id == 0 || thread_id > FINTE_MAX_FLOW_THREADS) {
        return finte_ret(FINTE_ERR_NOENT, 0);
    }
    uint32_t idx = thread_id - 1u;
    uint8_t bit = (uint8_t)(1u << idx);
    fflow_t *cur = finte_flow_current();
    if (cur == f && finte_thread_current() &&
        finte_thread_current()->id == idx) {
        return finte_ret(FINTE_ERR_DEADLOCK, 0);
    }
    fhandle_t self = f->self;
    finte_core_lock();
    int exists = 0;
    for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
        if (f->threads[i] && f->threads[i]->id == idx) {
            exists = 1;
            break;
        }
    }
    if (!exists && !(f->thread_done_mask & bit)) {
        finte_core_unlock();
        return finte_ret(FINTE_ERR_NOENT, 0);
    }
    if (!(f->thread_started_mask & bit) &&
        !(f->thread_done_mask & bit)) {
        finte_core_unlock();
        return finte_ret(FINTE_ERR_STATE, 0);
    }
    if (f->thread_done_mask & bit) {
        int code = f->thread_exit_code[idx];
        finte_core_unlock();
        if (exit_code) {
            *exit_code = code;
        }
        return finte_ret_ok(0);
    }
    if (f->state == FINTE_FLOW_DEAD) {
        int code = (int)f->exit_code;
        finte_core_unlock();
        if (exit_code) {
            *exit_code = code;
        }
        return finte_ret_ok(0);
    }
    finte_node_ref(self); /* keep the Flow object alive while waiting */
    finte_core_unlock();

    int code = 0;
    int again = 0;
    for (;;) {
        fflow_t *now = finte_flow_current();
        if (!now || !hal_cpu_self()->sched_ctx) {
            again = 1;
            break;
        }
        finte_flow_yield(now);
        finte_core_lock();
        if (f->thread_done_mask & bit) {
            code = f->thread_exit_code[idx];
            break;
        }
        if (f->state == FINTE_FLOW_DEAD) {
            code = (int)f->exit_code;
            break;
        }
        finte_core_unlock();
    }
    if (again) {
        finte_node_unref(self);
        return finte_ret(FINTE_ERR_AGAIN, 0);
    }
    finte_core_unlock();
    finte_node_unref(self);
    if (exit_code) {
        *exit_code = code;
    }
    return finte_ret_ok(0);
}

fhandle_t finte_flow_handle(fflow_t *f)
{
    return f ? f->self : FINTE_HANDLE_NONE;
}

fflow_t *finte_flow_lookup(fhandle_t flow)
{
    fnode_t *n = finte_node_get(flow);
    if (!n || n->type != FINTE_NODE_FLOW) {
        return NULL;
    }
    fflow_t *f = &finte_core.flows[n->index];
    return f->in_use ? f : NULL;
}

int finte_flow_alive(fhandle_t flow)
{
    fflow_t *f = finte_flow_lookup(flow);
    return f && f->state != FINTE_FLOW_DEAD && f->state != FINTE_FLOW_FREE &&
           f->state != FINTE_FLOW_CREATED;
}

fflow_t *finte_flow_current(void)
{
    return hal_cpu_self()->current;
}

fthread_t *finte_thread_current(void)
{
    return hal_cpu_self()->current_thread;
}

int finte_flow_cancelled(fflow_t *f)
{
    return f && (f->terminating || f->abort);
}

int finte_flow_running_threads(fflow_t *f)
{
    return f ? (int)__atomic_load_n(&f->running_threads, __ATOMIC_ACQUIRE) : 0;
}

void finte_flow_yield(fflow_t *f)
{
    fthread_t *t = f ? flow_current_thread(f) : NULL;
    if (!f || !t || !t->ctx || !hal_cpu_self()->sched_ctx) {
        return;
    }
    finte_core_lock();
    t->state = FINTE_THREAD_READY;
    finte_flow_refresh_state(f);
    uint32_t depth = finte_core_lock_suspend();
    hal_ctx_switch(t->ctx, hal_cpu_self()->sched_ctx);
    finte_core_lock_resume(depth);
    finte_flow_wait_remove_thread(t);
    if (f->terminating) {
        int code = f->terminate_code;
        finte_core_unlock();
        finte_flow_exit(f, code);
    }
    t->blocking = 0;
    t->wake_pending = 0;
    t->state = FINTE_THREAD_RUNNING;
    finte_flow_refresh_state(f);
    finte_core_unlock();
}

void finte_flow_sleep(fflow_t *f, uint64_t ns)
{
    fthread_t *t = f ? flow_current_thread(f) : NULL;
    if (!f || !t || !t->ctx || !hal_cpu_self()->sched_ctx) {
        return;
    }
    finte_core_lock();
    t->blocking = 1;
    finte_sched_sleep_thread(t, hal_now_ns() + ns);
    uint32_t depth = finte_core_lock_suspend();
    hal_ctx_switch(t->ctx, hal_cpu_self()->sched_ctx);
    finte_core_lock_resume(depth);
    if (f->terminating) {
        int code = f->terminate_code;
        finte_core_unlock();
        finte_flow_exit(f, code);
    }
    t->blocking = 0;
    t->wake_pending = 0;
    t->state = FINTE_THREAD_RUNNING;
    finte_flow_refresh_state(f);
    finte_core_unlock();
}

void finte_flow_wait_scheduled(fflow_t *f)
{
    fthread_t *t = f ? flow_current_thread(f) : NULL;
    if (!f || !t) {
        return;
    }
    if (!t->ctx || !hal_cpu_self()->sched_ctx) {
        t->blocking = 0;
        t->wake_pending = 0;
        t->state = FINTE_THREAD_RUNNING;
        finte_flow_refresh_state(f);
        return;
    }
    finte_core_lock();
    uint32_t depth = finte_core_lock_suspend();
    hal_ctx_switch(t->ctx, hal_cpu_self()->sched_ctx);
    finte_core_lock_resume(depth);
    if (f->terminating) {
        int code = f->terminate_code;
        finte_core_unlock();
        finte_flow_exit(f, code);
    }
    t->blocking = 0;
    t->wake_pending = 0;
    t->state = FINTE_THREAD_RUNNING;
    finte_flow_refresh_state(f);
    finte_core_unlock();
}

void finte_flow_block(fflow_t *f, fchan_t *ch, int is_send)
{
    fthread_t *t = f ? flow_current_thread(f) : NULL;
    if (!f || !t || !ch || !t->ctx || !hal_cpu_self()->sched_ctx) {
        return;
    }
    finte_core_lock();
    t->state = FINTE_THREAD_RUNNING;
    t->blocking = 1;
    t->wait_chan = ch;
    t->wait_send = (uint8_t)(is_send ? 1 : 0);
    t->wait_next = NULL;
    fthread_t **head = is_send ? &ch->wait_send : &ch->wait_recv;
    if (!*head) {
        *head = t;
    } else {
        fthread_t *it = *head;
        while (it->wait_next) {
            it = it->wait_next;
        }
        it->wait_next = t;
    }
    finte_flow_refresh_state(f);
    uint32_t depth = finte_core_lock_suspend();
    hal_ctx_switch(t->ctx, hal_cpu_self()->sched_ctx);
    finte_core_lock_resume(depth);
    if (f->terminating) {
        int code = f->terminate_code;
        finte_core_unlock();
        finte_flow_exit(f, code);
    }
    t->blocking = 0;
    t->wake_pending = 0;
    t->state = FINTE_THREAD_RUNNING;
    finte_flow_refresh_state(f);
    finte_core_unlock();
}

void finte_flow_wait_remove_thread(fthread_t *t)
{
    fflow_t *target = t ? t->wait_flow : NULL;
    if (!t) {
        return;
    }
    if (target) {
        fthread_t **pp = &target->waiters;
        while (*pp && *pp != t) {
            pp = &(*pp)->wait_next;
        }
        if (*pp == t) {
            *pp = t->wait_next;
        }
        t->wait_flow = NULL;
    }
    t->wait_next = NULL;
}

void finte_flow_wait_for(fflow_t *f, fflow_t *target)
{
    fthread_t *t = f ? flow_current_thread(f) : NULL;
    if (!f || !t || !target || target == f || !t->ctx ||
        !hal_cpu_self()->sched_ctx) {
        return;
    }
    finte_core_lock();
    if (target->state == FINTE_FLOW_DEAD || target->state == FINTE_FLOW_FREE ||
        target->state == FINTE_FLOW_CREATED) {
        finte_core_unlock();
        return;
    }
    finte_flow_wait_remove_thread(t);
    t->state = FINTE_THREAD_RUNNING;
    t->blocking = 1;
    t->wait_chan = NULL;
    t->wait_send = 0;
    t->wait_flow = target;
    t->wait_next = target->waiters;
    target->waiters = t;
    finte_flow_refresh_state(f);
    uint32_t depth = finte_core_lock_suspend();
    hal_ctx_switch(t->ctx, hal_cpu_self()->sched_ctx);
    finte_core_lock_resume(depth);
    if (f->terminating) {
        int code = f->terminate_code;
        finte_core_unlock();
        finte_flow_exit(f, code);
    }
    finte_flow_wait_remove_thread(t);
    t->blocking = 0;
    t->wake_pending = 0;
    t->state = FINTE_THREAD_RUNNING;
    finte_flow_refresh_state(f);
    finte_core_unlock();
}

void finte_flow_stop(fflow_t *f)
{
    fthread_t *t = f ? flow_current_thread(f) : NULL;
    if (!f || !t || !t->ctx || !hal_cpu_self()->sched_ctx) {
        return;
    }
    finte_core_lock();
    if (!f->user || !((fproc_t *)f->user)->stopped) {
        finte_core_unlock();
        return;
    }
    ((fproc_t *)f->user)->stop_acked = 1;
    t->blocking = 1;
    finte_sched_sleep_thread(t, hal_now_ns() + (1ull << 62));
    finte_flow_refresh_state(f);
    uint32_t depth = finte_core_lock_suspend();
    hal_ctx_switch(t->ctx, hal_cpu_self()->sched_ctx);
    finte_core_lock_resume(depth);
    if (f->terminating) {
        int code = f->terminate_code;
        finte_core_unlock();
        finte_flow_exit(f, code);
    }
    t->blocking = 0;
    t->wake_pending = 0;
    t->state = FINTE_THREAD_RUNNING;
    finte_flow_refresh_state(f);
    finte_core_unlock();
}

fret_t finte_flow_suspend(fhandle_t flow)
{
    fflow_t *f = finte_flow_lookup(flow);
    if (!f) {
        return finte_ret(FINTE_ERR_NOENT, 0);
    }
    fflow_t *cur = finte_flow_current();
    finte_core_lock();
    if (f->terminating || f->suspended ||
        f->state == FINTE_FLOW_DEAD || f->state == FINTE_FLOW_FREE ||
        f->state == FINTE_FLOW_TERMINATING) {
        finte_core_unlock();
        return finte_ret(FINTE_ERR_STATE, 0);
    }
    int started = f->started;
    fhandle_t self = f->self;
    if (started) {
        finte_node_ref(self);
    }
    finte_sched_flow_suspend(f);
    finte_core_unlock();
    if (!started || cur == f) {
        if (started) {
            finte_node_unref(self);
        }
        return finte_ret_ok(0);
    }
    /* Wait for any Thread that was already dispatched before the suspend
     * request to return to the scheduler. */
    int busy = 0;
    while (finte_sched_flow_busy(f) &&
           f->in_use && f->state != FINTE_FLOW_DEAD &&
           f->state != FINTE_FLOW_FREE) {
        if (cur && hal_cpu_self()->sched_ctx) {
            finte_flow_yield(cur);
            cur = finte_flow_current();
        } else {
            busy = 1;
            break;
        }
    }
    int dead = f->state == FINTE_FLOW_DEAD;
    if (started) {
        finte_node_unref(self);
    }
    if (busy) {
        return finte_ret(FINTE_ERR_BUSY, 0);
    }
    if (dead) {
        return finte_ret(FINTE_ERR_STATE, 0);
    }
    return finte_ret_ok(0);
}

fret_t finte_flow_resume(fhandle_t flow)
{
    fflow_t *f = finte_flow_lookup(flow);
    if (!f) {
        return finte_ret(FINTE_ERR_NOENT, 0);
    }
    finte_core_lock();
    if (!f->suspended || f->terminating ||
        f->state == FINTE_FLOW_DEAD || f->state == FINTE_FLOW_FREE ||
        f->state == FINTE_FLOW_TERMINATING) {
        finte_core_unlock();
        return finte_ret(FINTE_ERR_STATE, 0);
    }
    finte_sched_flow_resume(f);
    finte_core_unlock();
    return finte_ret_ok(0);
}

/* Begin termination under the core lock. Returns -1 for an already dead/free
 * Flow, 0 when termination completed synchronously (unstarted Flow), or 1
 * when the started Flow is terminating and callers should wait for
 * quiescence. */
static int flow_terminate_begin_locked(fflow_t *f, int code)
{
    if (!f || !f->in_use) {
        return -1;
    }
    if (f->state == FINTE_FLOW_DEAD || f->state == FINTE_FLOW_FREE) {
        return -1;
    }
    if (f->terminating) {
        return f->started ? 1 : 0;
    }
    if (!f->started) {
        f->state = FINTE_FLOW_DEAD;
        f->exit_code = (uint32_t)code;
        f->thread = NULL;
        f->serial_scheduled = NULL;
        f->serial_head = NULL;
        f->serial_tail = NULL;
        f->thread_count = 0;
        f->live_threads = 0;
        f->running_threads = 0;
        for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
            fthread_t *t = f->threads[i];
            if (!t) {
                continue;
            }
            if (t->id < FINTE_MAX_FLOW_THREADS) {
                f->thread_done_mask |= (uint8_t)(1u << t->id);
                f->thread_exit_code[t->id] = code;
            }
            finte_thread_release(t);
            f->threads[i] = NULL;
        }
        flow_wake_waiters_locked(f);
        finte_cap_drop_all(f);
        return 0;
    }
    f->terminating = 1;
    f->abort = 1;
    f->terminate_code = code;
    f->suspended = 0;
    f->state = FINTE_FLOW_TERMINATING;
    finte_sched_flow_cancel(f);
    return 1;
}

static void flow_terminate_wait(fflow_t *f)
{
    fflow_t *cur = finte_flow_current();
    if (!cur || cur == f || !hal_cpu_self()->sched_ctx) {
        return;
    }
    while (f->in_use && f->state != FINTE_FLOW_DEAD &&
           f->state != FINTE_FLOW_FREE) {
        finte_flow_yield(cur);
        cur = finte_flow_current();
        if (!cur || cur == f) {
            break;
        }
    }
}

fret_t finte_flow_terminate(fhandle_t flow, int code)
{
    fflow_t *f = finte_flow_lookup(flow);
    if (!f) {
        return finte_ret(FINTE_ERR_NOENT, 0);
    }
    finte_core_lock();
    int started = f->started;
    int r = flow_terminate_begin_locked(f, code);
    fhandle_t self = f->self;
    if (r < 0) {
        finte_core_unlock();
        return finte_ret(FINTE_ERR_STATE, 0);
    }
    if (started) {
        finte_node_ref(self);
    }
    finte_core_unlock();
    if (r == 1 && started) {
        flow_terminate_wait(f);
    }
    if (started) {
        finte_node_unref(self);
    }
    return finte_ret_ok(0);
}

void finte_flow_exit(fflow_t *f, int code)
{
    if (!f || !f->in_use) {
        hal_panic("flow exit without flow");
    }
    fthread_t *t = flow_current_thread(f);
    if (!t) {
        t = f->thread;
    }
    if (!t) {
        hal_panic("flow exit without thread");
    }
    finte_proc_pipe_remove_thread(t);
    finte_core_lock();
    if (f->terminating) {
        code = f->terminate_code;
    }
    flow_thread_dead_locked(f, t, code);
    (void)finte_core_lock_suspend();
    if (hal_cpu_self()->sched_ctx && t->ctx) {
        hal_ctx_switch(t->ctx, hal_cpu_self()->sched_ctx);
    }
    /* A finished thread must never be resumed. */
    hal_panic("dead flow resumed");
}

/* ---- Flow groups ---- */

static fflow_group_t *flow_group_lookup(fhandle_t group)
{
    fnode_t *n = finte_node_get(group);
    if (!n || n->type != FINTE_NODE_FLOW_GROUP ||
        n->index >= FINTE_MAX_FLOW_GROUPS) {
        return NULL;
    }
    fflow_group_t *g = &finte_core.flow_groups[n->index];
    return g->in_use ? g : NULL;
}

fhandle_t finte_flow_group_create(const char *name)
{
    finte_core_lock();
    for (uint32_t i = 0; i < FINTE_MAX_FLOW_GROUPS; i++) {
        fflow_group_t *g = &finte_core.flow_groups[i];
        if (g->in_use) {
            continue;
        }
        finte_memset(g, 0, sizeof(*g));
        fhandle_t h = finte_node_alloc(FINTE_NODE_FLOW_GROUP, i, 0);
        if (!finte_handle_valid(h)) {
            finte_core_unlock();
            return FINTE_HANDLE_NONE;
        }
        g->in_use = 1;
        g->self = h;
        finte_strlcpy(g->name, name ? name : "flow-group", sizeof(g->name));
        finte_core_unlock();
        return h;
    }
    finte_core_unlock();
    return FINTE_HANDLE_NONE;
}

fret_t finte_flow_group_add(fhandle_t group, fhandle_t flow)
{
    finte_core_lock();
    fflow_group_t *g = flow_group_lookup(group);
    fflow_t *f = finte_flow_lookup(flow);
    if (!g || !f) {
        finte_core_unlock();
        return finte_ret(FINTE_ERR_NOENT, 0);
    }
    if (f->state == FINTE_FLOW_DEAD || f->state == FINTE_FLOW_FREE) {
        finte_core_unlock();
        return finte_ret(FINTE_ERR_STATE, 0);
    }
    for (uint32_t i = 0; i < g->member_count; i++) {
        if (g->members[i] == flow) {
            finte_core_unlock();
            return finte_ret_ok((uint64_t)i);
        }
    }
    if (g->member_count >= FINTE_FLOW_GROUP_MEMBERS) {
        finte_core_unlock();
        return finte_ret(FINTE_ERR_LIMIT, 0);
    }
    g->members[g->member_count] = flow;
    finte_node_ref(flow);
    uint64_t index = g->member_count++;
    finte_core_unlock();
    return finte_ret_ok(index);
}

fret_t finte_flow_group_remove(fhandle_t group, fhandle_t flow)
{
    finte_core_lock();
    fflow_group_t *g = flow_group_lookup(group);
    if (!g) {
        finte_core_unlock();
        return finte_ret(FINTE_ERR_NOENT, 0);
    }
    for (uint32_t i = 0; i < g->member_count; i++) {
        if (g->members[i] == flow) {
            for (uint32_t j = i + 1; j < g->member_count; j++) {
                g->members[j - 1] = g->members[j];
            }
            g->member_count--;
            g->members[g->member_count] = FINTE_HANDLE_NONE;
            finte_core_unlock();
            finte_node_unref(flow);
            return finte_ret_ok(0);
        }
    }
    finte_core_unlock();
    return finte_ret(FINTE_ERR_NOENT, 0);
}

static uint32_t flow_group_snapshot(fhandle_t group,
                                    fhandle_t *members, uint32_t cap)
{
    finte_core_lock();
    fflow_group_t *g = flow_group_lookup(group);
    if (!g) {
        finte_core_unlock();
        return UINT32_MAX;
    }
    uint32_t n = g->member_count;
    if (n > cap) {
        n = cap;
    }
    finte_memcpy(members, g->members, (size_t)n * sizeof(members[0]));
    finte_core_unlock();
    return n;
}

fret_t finte_flow_group_suspend(fhandle_t group)
{
    fhandle_t members[FINTE_FLOW_GROUP_MEMBERS];
    uint32_t n = flow_group_snapshot(group, members,
                                     FINTE_FLOW_GROUP_MEMBERS);
    if (n == UINT32_MAX) {
        return finte_ret(FINTE_ERR_NOENT, 0);
    }
    fflow_t *cur = finte_flow_current();
    fhandle_t selfm[FINTE_FLOW_GROUP_MEMBERS];
    uint32_t nself = 0;
    fret_t first = finte_ret_ok(0);
    for (uint32_t i = 0; i < n; i++) {
        fflow_t *m = finte_flow_lookup(members[i]);
        if (!m || m->state == FINTE_FLOW_DEAD ||
            m->state == FINTE_FLOW_FREE || m->suspended) {
            continue;
        }
        if (cur && cur->in_use && cur->self == members[i]) {
            selfm[nself++] = members[i];
            continue;
        }
        fret_t r = finte_flow_suspend(members[i]);
        if (finte_failed(r) && first.status == FINTE_OK) {
            first = r;
        }
    }
    /* If the calling Flow is a member, suspend it last so its own control
     * thread can quiesce the other members first. */
    for (uint32_t i = 0; i < nself; i++) {
        fflow_t *m = finte_flow_lookup(selfm[i]);
        if (!m || m->state == FINTE_FLOW_DEAD ||
            m->state == FINTE_FLOW_FREE || m->suspended) {
            continue;
        }
        fret_t r = finte_flow_suspend(selfm[i]);
        if (finte_failed(r) && first.status == FINTE_OK) {
            first = r;
        }
    }
    return first;
}

fret_t finte_flow_group_resume(fhandle_t group)
{
    fhandle_t members[FINTE_FLOW_GROUP_MEMBERS];
    uint32_t n = flow_group_snapshot(group, members,
                                     FINTE_FLOW_GROUP_MEMBERS);
    if (n == UINT32_MAX) {
        return finte_ret(FINTE_ERR_NOENT, 0);
    }
    fflow_t *cur = finte_flow_current();
    fhandle_t selfm[FINTE_FLOW_GROUP_MEMBERS];
    uint32_t nself = 0;
    fret_t first = finte_ret_ok(0);
    for (uint32_t i = 0; i < n; i++) {
        fflow_t *m = finte_flow_lookup(members[i]);
        if (!m || m->state == FINTE_FLOW_DEAD ||
            m->state == FINTE_FLOW_FREE || !m->suspended) {
            continue;
        }
        if (cur && cur->in_use && cur->self == members[i]) {
            selfm[nself++] = members[i];
            continue;
        }
        fret_t r = finte_flow_resume(members[i]);
        if (finte_failed(r) && first.status == FINTE_OK) {
            first = r;
        }
    }
    for (uint32_t i = 0; i < nself; i++) {
        fflow_t *m = finte_flow_lookup(selfm[i]);
        if (!m || m->state == FINTE_FLOW_DEAD ||
            m->state == FINTE_FLOW_FREE || !m->suspended) {
            continue;
        }
        fret_t r = finte_flow_resume(selfm[i]);
        if (finte_failed(r) && first.status == FINTE_OK) {
            first = r;
        }
    }
    return first;
}

fret_t finte_flow_group_terminate(fhandle_t group, int code)
{
    fhandle_t members[FINTE_FLOW_GROUP_MEMBERS];
    uint32_t n = flow_group_snapshot(group, members,
                                     FINTE_FLOW_GROUP_MEMBERS);
    if (n == UINT32_MAX) {
        return finte_ret(FINTE_ERR_NOENT, 0);
    }
    /* Two-phase shutdown: request termination on every member first so a
     * quiescence wait for one member cannot let its peers keep running. */
    fflow_t *cur = finte_flow_current();
    fhandle_t selfm[FINTE_FLOW_GROUP_MEMBERS];
    uint32_t nself = 0;
    fhandle_t wait[FINTE_FLOW_GROUP_MEMBERS];
    uint32_t nwait = 0;
    finte_core_lock();
    for (uint32_t i = 0; i < n; i++) {
        fflow_t *m = finte_flow_lookup(members[i]);
        if (!m) {
            continue;
        }
        if (cur && cur->in_use && cur->self == members[i]) {
            selfm[nself++] = members[i];
            continue;
        }
        int r = flow_terminate_begin_locked(m, code);
        if (r == 1 && nwait < FINTE_FLOW_GROUP_MEMBERS) {
            wait[nwait++] = members[i];
        }
    }
    finte_core_unlock();
    for (uint32_t i = 0; i < nwait; i++) {
        fflow_t *m = finte_flow_lookup(wait[i]);
        if (!m || m == cur) {
            continue;
        }
        flow_terminate_wait(m);
        cur = finte_flow_current();
    }
    /* Terminate the calling Flow last; it unwinds at its next scheduling
     * point instead of blocking the group wait on itself. */
    if (nself) {
        finte_core_lock();
        for (uint32_t i = 0; i < nself; i++) {
            fflow_t *m = finte_flow_lookup(selfm[i]);
            if (m) {
                (void)flow_terminate_begin_locked(m, code);
            }
        }
        finte_core_unlock();
    }
    return finte_ret_ok(0);
}

uint32_t finte_flow_group_count(fhandle_t group)
{
    finte_core_lock();
    fflow_group_t *g = flow_group_lookup(group);
    uint32_t count = g ? g->member_count : 0;
    finte_core_unlock();
    return count;
}
