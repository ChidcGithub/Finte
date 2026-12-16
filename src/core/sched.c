/* Multi-core thread scheduler.
 *
 * Each Flow owns one primary Thread in the serial-only stage. Run queues and
 * their locks are per-CPU; a smaller state lock protects sleep/throttle lists
 * and blocked/ready transitions. An idle CPU can steal one ready Thread from a
 * busier queue (stealing is currently disabled while the wake/switch path is
 * validated). The BSP owns batch finalization, but every CPU can refill
 * sleepers and throttled Threads.
 */
#include "finte/object.h"
#include "finte/process.h"

static void wait_list_remove_locked(fthread_t *t);
static void sleep_list_remove_locked(fthread_t *t);
static void serial_list_remove_locked(fflow_t *f, fthread_t *t);

static volatile int g_state_lock;
static volatile int g_batch;

static int batch_active(void)
{
    return __atomic_load_n(&g_batch, __ATOMIC_ACQUIRE);
}

static void batch_set(int value)
{
    __atomic_store_n(&g_batch, value, __ATOMIC_RELEASE);
}

static int band_of(const fthread_t *t)
{
    return t->priority == 0 ? 0 : 1;
}

static uint64_t state_lock(void)
{
    uint64_t flags = hal_irq_save();
    hal_spin_lock(&g_state_lock);
    return flags;
}

static void state_unlock(uint64_t flags)
{
    hal_spin_unlock(&g_state_lock);
    hal_irq_restore(flags);
}

static uint64_t runq_lock(fcpu_t *cpu)
{
    uint64_t flags = hal_irq_save();
    hal_spin_lock(&cpu->runq_lock);
    return flags;
}

static void runq_unlock(fcpu_t *cpu, uint64_t flags)
{
    hal_spin_unlock(&cpu->runq_lock);
    hal_irq_restore(flags);
}

static void runq_push_locked(fcpu_t *cpu, fthread_t *t)
{
    int band = band_of(t);
    t->next_run = NULL;
    if (!cpu->runq[band]) {
        cpu->runq[band] = t;
        cpu->runq_tail[band] = t;
    } else {
        cpu->runq_tail[band]->next_run = t;
        cpu->runq_tail[band] = t;
    }
}

static fthread_t *runq_take_locked(fcpu_t *cpu)
{
    for (int band = 0; band < 2; band++) {
        fthread_t *t = cpu->runq[band];
        if (!t) {
            continue;
        }
        cpu->runq[band] = t->next_run;
        if (!cpu->runq[band]) {
            cpu->runq_tail[band] = NULL;
        }
        t->next_run = NULL;
        return t;
    }
    return NULL;
}

static int runq_remove_locked(fcpu_t *cpu, fthread_t *t)
{
    for (int band = 0; band < 2; band++) {
        fthread_t **pp = &cpu->runq[band];
        while (*pp) {
            if (*pp == t) {
                *pp = t->next_run;
                if (cpu->runq_tail[band] == t || !cpu->runq_tail[band]) {
                    cpu->runq_tail[band] = cpu->runq[band];
                    while (cpu->runq_tail[band] &&
                           cpu->runq_tail[band]->next_run) {
                        cpu->runq_tail[band] =
                            cpu->runq_tail[band]->next_run;
                    }
                }
                t->next_run = NULL;
                return 1;
            }
            pp = &(*pp)->next_run;
        }
    }
    return 0;
}

static void wake_queued(void)
{
    uint32_t n = hal_cpu_count();
    uint32_t mask = 0;
    for (uint32_t i = 0; i < n && i < FINTE_MAX_CPUS; i++) {
        fcpu_t *cpu = hal_cpu_slot(i);
        if (!cpu) {
            continue;
        }
        uint64_t flags = runq_lock(cpu);
        if (cpu->runq[0] || cpu->runq[1]) {
            mask |= 1u << i;
        }
        runq_unlock(cpu, flags);
    }
    for (uint32_t i = 0; i < n && i < FINTE_MAX_CPUS; i++) {
        if (mask & (1u << i)) {
            hal_cpu_wake(i);
        }
    }
}

static fcpu_t *thread_cpu(fthread_t *t)
{
    fcpu_t *cpu = hal_cpu_slot(t->cpu);
    if (!cpu || !cpu->online) {
        cpu = hal_cpu_slot(0);
    }
    return cpu;
}

static void remove_throttle_locked(fthread_t *t)
{
    fthread_t **pp = &finte_core.throttle;
    while (*pp) {
        if (*pp == t) {
            *pp = t->next_throttle;
            t->next_throttle = NULL;
            return;
        }
        pp = &(*pp)->next_throttle;
    }
    t->next_throttle = NULL;
}

static void serial_list_remove_locked(fflow_t *f, fthread_t *t)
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

/* Called with the state lock held. Pushes directly into the CPU run queue. */
static void enqueue_raw_locked(fthread_t *t)
{
    if (!t || !t->in_use || !t->flow || t->queued) {
        return;
    }
    fcpu_t *cpu = thread_cpu(t);
    uint64_t flags = runq_lock(cpu);
    t->cpu = cpu->id;
    t->state = FINTE_THREAD_READY;
    t->queued = 1;
    runq_push_locked(cpu, t);
    runq_unlock(cpu, flags);
    finte_flow_refresh_state(t->flow);
}

void finte_sched_serial_schedule_locked(fflow_t *f)
{
    if (!f || !f->in_use || f->mode != FINTE_FLOW_MODE_SERIAL ||
        f->suspended || f->terminating || f->serial_scheduled) {
        return;
    }
    while (f->serial_head) {
        fthread_t *t = f->serial_head;
        f->serial_head = t->serial_next;
        t->serial_next = NULL;
        t->serial_queued = 0;
        if (f->serial_tail == t) {
            f->serial_tail = NULL;
        }
        if (!t->in_use || t->state != FINTE_THREAD_READY || t->flow != f) {
            continue;
        }
        f->serial_scheduled = t;
        enqueue_raw_locked(t);
        return;
    }
}

/* Called with the state lock held. */
static void enqueue_locked(fthread_t *t)
{
    if (!t || !t->in_use || !t->flow || t->queued || t->serial_queued ||
        t->state == FINTE_THREAD_DEAD || t->state == FINTE_THREAD_FREE ||
        t->state == FINTE_THREAD_CREATED) {
        return;
    }
    fflow_t *f = t->flow;
    if (f->suspended && !f->terminating) {
        t->state = FINTE_THREAD_SUSPENDED;
        t->suspended_ready = 1;
        t->queued = 0;
        f->state = FINTE_FLOW_SUSPENDED;
        return;
    }
    if (f->mode == FINTE_FLOW_MODE_SERIAL && !f->terminating) {
        t->state = FINTE_THREAD_READY;
        t->suspended_ready = 0;
        t->queued = 0;
        t->serial_next = NULL;
        t->serial_queued = 1;
        if (f->serial_tail) {
            f->serial_tail->serial_next = t;
        } else {
            f->serial_head = t;
        }
        f->serial_tail = t;
        finte_sched_serial_schedule_locked(f);
        return;
    }
    enqueue_raw_locked(t);
}

void finte_sched_enqueue_thread(fthread_t *t)
{
    if (!t || !t->in_use || !t->flow || t->state == FINTE_THREAD_DEAD ||
        t->state == FINTE_THREAD_FREE || t->state == FINTE_THREAD_CREATED) {
        return;
    }
    uint64_t flags = state_lock();
    enqueue_locked(t);
    uint32_t target = t->cpu;
    state_unlock(flags);
    if (batch_active()) {
        hal_cpu_wake(target);
    }
}

void finte_sched_enqueue(fflow_t *f)
{
    if (f) {
        finte_sched_enqueue_thread(f->thread);
    }
}

void finte_sched_throttle_thread(fthread_t *t)
{
    if (!t || !t->in_use || !t->flow) {
        return;
    }
    uint64_t flags = state_lock();
    t->state = FINTE_THREAD_THROTTLED;
    if (t->flow->mode == FINTE_FLOW_MODE_SERIAL &&
        t->flow->serial_scheduled == t) {
        t->flow->serial_scheduled = NULL;
    }
    t->next_throttle = finte_core.throttle;
    finte_core.throttle = t;
    finte_flow_refresh_state(t->flow);
    state_unlock(flags);
}

void finte_sched_throttle(fflow_t *f)
{
    if (f) {
        finte_sched_throttle_thread(f->thread);
    }
}

void finte_sched_flow_suspend(fflow_t *f)
{
    if (!f) {
        return;
    }
    uint64_t flags = state_lock();
    if (f->in_use && f->state != FINTE_FLOW_DEAD &&
        f->state != FINTE_FLOW_FREE) {
        f->suspended = 1;
        f->state = FINTE_FLOW_SUSPENDED;
        /* Quiesce everything that is merely runnable right now. Threads
         * already executing return to this state at their next scheduling
         * point; blocked Threads keep their wait state and are treated as
         * suspended-ready when woken. */
        for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
            fthread_t *t = f->threads[i];
            if (!t || t->state != FINTE_THREAD_READY) {
                continue;
            }
            if (t->queued) {
                fcpu_t *cpu = thread_cpu(t);
                uint64_t qf = runq_lock(cpu);
                runq_remove_locked(cpu, t);
                t->queued = 0;
                runq_unlock(cpu, qf);
            }
            if (t->serial_queued) {
                serial_list_remove_locked(f, t);
            }
            if (f->serial_scheduled == t) {
                f->serial_scheduled = NULL;
            }
            t->serial_next = NULL;
            t->state = FINTE_THREAD_SUSPENDED;
            t->suspended_ready = 1;
        }
    }
    state_unlock(flags);
}

void finte_sched_flow_resume(fflow_t *f)
{
    if (!f) {
        return;
    }
    uint64_t flags = state_lock();
    if (f->in_use && !f->terminating) {
        f->suspended = 0;
        for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
            fthread_t *t = f->threads[i];
            if (!t || t->state != FINTE_THREAD_SUSPENDED ||
                !t->suspended_ready) {
                continue;
            }
            t->suspended_ready = 0;
            t->state = FINTE_THREAD_READY;
            enqueue_locked(t);
        }
        finte_flow_refresh_state(f);
    }
    state_unlock(flags);
    wake_queued();
}

int finte_sched_flow_busy(fflow_t *f)
{
    if (!f || !f->in_use) {
        return 0;
    }
    uint64_t flags = state_lock();
    int busy = __atomic_load_n(&f->running_threads, __ATOMIC_ACQUIRE) != 0;
    if (!busy) {
        for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
            fthread_t *t = f->threads[i];
            if (t && (t->state == FINTE_THREAD_RUNNING ||
                      t->state == FINTE_THREAD_READY ||
                      t->serial_queued || t->queued)) {
                busy = 1;
                break;
            }
        }
    }
    state_unlock(flags);
    return busy;
}

void finte_sched_flow_cancel(fflow_t *f)
{
    if (!f) {
        return;
    }
    uint64_t flags = state_lock();
    f->terminating = 1;
    f->abort = 1;
    f->suspended = 0;
    f->state = FINTE_FLOW_TERMINATING;
    f->serial_scheduled = NULL;
    for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
        fthread_t *t = f->threads[i];
        if (!t || t->state == FINTE_THREAD_DEAD ||
            t->state == FINTE_THREAD_FREE || t->state == FINTE_THREAD_RUNNING ||
            t->state == FINTE_THREAD_CREATED) {
            continue;
        }
        if (t->queued) {
            fcpu_t *cpu = thread_cpu(t);
            uint64_t qf = runq_lock(cpu);
            runq_remove_locked(cpu, t);
            t->queued = 0;
            runq_unlock(cpu, qf);
        }
        if (t->wait_chan) {
            wait_list_remove_locked(t);
        } else if (t->wait_flow) {
            finte_flow_wait_remove_thread(t);
        }
        if (t->state == FINTE_THREAD_SLEEPING) {
            sleep_list_remove_locked(t);
        } else if (t->state == FINTE_THREAD_THROTTLED) {
            remove_throttle_locked(t);
        }
        t->serial_next = NULL;
        t->serial_queued = 0;
        t->blocking = 0;
        t->wake_pending = 0;
        t->suspended_ready = 0;
        t->state = FINTE_THREAD_READY;
        enqueue_raw_locked(t);
    }
    f->serial_head = NULL;
    f->serial_tail = NULL;
    state_unlock(flags);
    wake_queued();
}

void finte_sched_remove_thread_locked(fthread_t *t)
{
    if (!t) {
        return;
    }
    fflow_t *f = t->flow;
    if (f && f->mode == FINTE_FLOW_MODE_SERIAL && f->serial_scheduled == t) {
        f->serial_scheduled = NULL;
    }
    if (t->queued) {
        fcpu_t *cpu = thread_cpu(t);
        uint64_t qf = runq_lock(cpu);
        runq_remove_locked(cpu, t);
        t->queued = 0;
        runq_unlock(cpu, qf);
    }
    if (t->wait_chan) {
        wait_list_remove_locked(t);
    }
    if (t->state == FINTE_THREAD_SLEEPING) {
        sleep_list_remove_locked(t);
    } else if (t->state == FINTE_THREAD_THROTTLED) {
        remove_throttle_locked(t);
    }
    if (f && t->serial_queued) {
        serial_list_remove_locked(f, t);
    }
    t->serial_next = NULL;
}

void finte_sched_sleep_thread(fthread_t *t, uint64_t wake_ns)
{
    if (!t || !t->in_use || !t->flow) {
        return;
    }
    uint64_t flags = state_lock();
    t->wake_ns = wake_ns;
    t->state = FINTE_THREAD_SLEEPING;
    t->next_sleep = finte_core.sleepers;
    finte_core.sleepers = t;
    finte_flow_refresh_state(t->flow);
    state_unlock(flags);
}

/* Atomically mark a Thread as blocking and put it on the sleeper list. Used
 * by event waits (pipes) whose caller holds a separate wait-queue lock, so a
 * waker can never observe a half-installed wait. */
void finte_sched_sleep_block_thread(fthread_t *t, uint64_t wake_ns)
{
    if (!t || !t->in_use || !t->flow) {
        return;
    }
    uint64_t flags = state_lock();
    t->blocking = 1;
    t->wait_chan = NULL;
    t->wait_send = 0;
    t->wake_ns = wake_ns;
    t->state = FINTE_THREAD_SLEEPING;
    t->next_sleep = finte_core.sleepers;
    finte_core.sleepers = t;
    finte_flow_refresh_state(t->flow);
    state_unlock(flags);
}

void finte_sched_sleep(fflow_t *f, uint64_t wake_ns)
{
    if (f) {
        finte_sched_sleep_thread(f->thread, wake_ns);
    }
}

static fthread_t *runq_pop_cpu(fcpu_t *cpu)
{
    uint64_t flags = runq_lock(cpu);
    fthread_t *t = runq_take_locked(cpu);
    if (t) {
        t->queued = 0;
        t->state = FINTE_THREAD_RUNNING;
    }
    runq_unlock(cpu, flags);
    return t;
}

static void wait_list_remove_locked(fthread_t *t)
{
    if (!t || !t->wait_chan) {
        return;
    }
    fchan_t *ch = t->wait_chan;
    fthread_t **head = t->wait_send ? &ch->wait_send : &ch->wait_recv;
    fthread_t **pp = head;
    while (*pp && *pp != t) {
        pp = &(*pp)->wait_next;
    }
    if (*pp == t) {
        *pp = t->wait_next;
    }
    t->wait_next = NULL;
    t->wait_chan = NULL;
    t->wait_send = 0;
}

static void sleep_list_remove_locked(fthread_t *t)
{
    fthread_t **pp = &finte_core.sleepers;
    while (*pp) {
        if (*pp == t) {
            *pp = t->next_sleep;
            t->next_sleep = NULL;
            return;
        }
        pp = &(*pp)->next_sleep;
    }
}

void finte_sched_wake_thread(fthread_t *t)
{
    if (!t || !t->in_use || !t->flow) {
        return;
    }
    uint64_t flags = state_lock();
    if (t->blocking) {
        if (t->wait_chan) {
            wait_list_remove_locked(t);
        } else if (t->state == FINTE_THREAD_SLEEPING) {
            sleep_list_remove_locked(t);
        }
        t->wake_pending = 1;
        state_unlock(flags);
        return;
    }
    if (t->state == FINTE_THREAD_CREATED || t->state == FINTE_THREAD_RUNNING ||
        t->state == FINTE_THREAD_READY || t->state == FINTE_THREAD_DEAD ||
        t->state == FINTE_THREAD_FREE) {
        state_unlock(flags);
        return;
    }
    if (t->state == FINTE_THREAD_BLOCKED) {
        wait_list_remove_locked(t);
    } else if (t->state == FINTE_THREAD_SLEEPING) {
        sleep_list_remove_locked(t);
    }
    enqueue_locked(t);
    uint32_t target = t->cpu;
    state_unlock(flags);
    if (batch_active()) {
        hal_cpu_wake(target);
    }
}

void finte_sched_wake(fflow_t *f)
{
    if (f) {
        finte_sched_wake_thread(f->thread);
    }
}

static int throttle_refill(void)
{
    uint64_t flags = state_lock();
    fthread_t *t = finte_core.throttle;
    finte_core.throttle = NULL;
    int n = 0;
    while (t) {
        fthread_t *next = t->next_throttle;
        t->next_throttle = NULL;
        if (t->flow) {
            t->flow->fuel = t->flow->fuel_max;
        }
        enqueue_locked(t);
        n++;
        t = next;
    }
    if (n) {
        finte_core.epochs++;
        finte_core.stats.epochs = finte_core.epochs;
    }
    state_unlock(flags);
    if (n) {
        wake_queued();
    }
    return n;
}

static int wake_sleepers(void)
{
    uint64_t now = hal_now_ns();
    uint64_t flags = state_lock();
    int n = 0;
    fthread_t **pp = &finte_core.sleepers;
    while (*pp) {
        fthread_t *t = *pp;
        if (now >= t->wake_ns) {
            *pp = t->next_sleep;
            t->next_sleep = NULL;
            if (t->blocking) {
                t->wake_pending = 1;
            } else {
                enqueue_locked(t);
            }
            n++;
        } else {
            pp = &t->next_sleep;
        }
    }
    state_unlock(flags);
    if (n) {
        wake_queued();
    }
    return n;
}

/* Timer hook: sleepers must expire even while a CPU-bound Flow never yields.
 * Called from the timer IRQ before the preemption decision. */
void finte_sched_tick(void)
{
    if (!batch_active()) {
        return;
    }
    (void)wake_sleepers();
}

static uint64_t next_sleep_ns(void)
{
    uint64_t flags = state_lock();
    uint64_t best = 0;
    for (fthread_t *t = finte_core.sleepers; t; t = t->next_sleep) {
        uint64_t now = hal_now_ns();
        uint64_t delta = t->wake_ns > now ? t->wake_ns - now : 0;
        if (best == 0 || delta < best) {
            best = delta;
        }
    }
    state_unlock(flags);
    return best;
}

static int any_running_or_queued(void)
{
    uint64_t flags = state_lock();
    int found = 0;
    /* A CPU keeps current/current_thread set through scheduler teardown
     * (including context destruction and Thread release). Do not let the
     * owner end the batch and reset core state while an AP is still there. */
    for (uint32_t i = 0; i < FINTE_MAX_CPUS; i++) {
        fcpu_t *cpu = hal_cpu_slot(i);
        if (!cpu || !cpu->online) {
            continue;
        }
        if (__atomic_load_n(&cpu->current_thread, __ATOMIC_ACQUIRE) != NULL ||
            __atomic_load_n(&cpu->current, __ATOMIC_ACQUIRE) != NULL) {
            found = 1;
            break;
        }
    }
    /* Scan Threads as well as Flow aggregates: a Thread popped by another
     * CPU can be RUNNING while its Flow aggregate is momentarily stale, and
     * terminating Flows still have Threads to reap before the batch ends. */
    for (uint32_t i = 0; i < FINTE_MAX_THREADS && !found; i++) {
        fthread_t *t = &finte_core.threads[i];
        if (!t->in_use) {
            continue;
        }
        if (t->state == FINTE_THREAD_READY ||
            t->state == FINTE_THREAD_RUNNING) {
            found = 1;
            break;
        }
        if (t->flow && t->flow->in_use &&
            (t->flow->state == FINTE_FLOW_TERMINATING ||
             t->flow->state == FINTE_FLOW_RUNNING)) {
            found = 1;
            break;
        }
    }
    if (!found) {
        for (uint32_t i = 0; i < FINTE_MAX_FLOWS; i++) {
            fflow_t *f = &finte_core.flows[i];
            if (!f->in_use) {
                continue;
            }
            if (f->state == FINTE_FLOW_RUNNING ||
                f->state == FINTE_FLOW_READY ||
                f->state == FINTE_FLOW_TERMINATING ||
                __atomic_load_n(&f->running_threads, __ATOMIC_ACQUIRE) != 0) {
                found = 1;
                break;
            }
        }
    }
    state_unlock(flags);
    return found;
}

static int any_blocked(void)
{
    uint64_t flags = state_lock();
    int found = 0;
    for (uint32_t i = 0; i < FINTE_MAX_FLOWS; i++) {
        fflow_t *f = &finte_core.flows[i];
        if (!f->in_use || f->state != FINTE_FLOW_BLOCKED) {
            continue;
        }
        for (uint32_t j = 0; j < FINTE_MAX_FLOW_THREADS; j++) {
            fthread_t *t = f->threads[j];
            if (t && t->state == FINTE_THREAD_BLOCKED &&
                !t->wake_pending) {
                found = 1;
                break;
            }
        }
        if (found) {
            break;
        }
    }
    state_unlock(flags);
    return found;
}

void finte_sched_switch_out_thread(fthread_t *t)
{
    fcpu_t *cpu = hal_cpu_self();
    if (t && t->ctx && cpu->sched_ctx) {
        hal_ctx_switch(t->ctx, cpu->sched_ctx);
    }
}

void finte_sched_switch_out(fflow_t *f)
{
    if (f) {
        finte_sched_switch_out_thread(f->thread);
    }
}

/* Called from the timer IRQ while t is executing. The scheduler resumes on
 * this CPU's stack, sees READY, and enqueues the Thread. */
void finte_sched_preempt_thread(fthread_t *t)
{
    if (!t) {
        return;
    }
    uint64_t flags = state_lock();
    if (t->state != FINTE_THREAD_RUNNING || t->blocking) {
        /* A cooperative block/sleep transition has already committed to
         * switching out; do not preempt inside its IRQ-enabled window. */
        state_unlock(flags);
        return;
    }
    t->state = FINTE_THREAD_READY;
    if (t->flow) {
        finte_flow_refresh_state(t->flow);
    }
    state_unlock(flags);
    finte_sched_switch_out_thread(t);
}

void finte_sched_preempt(fflow_t *f)
{
    fcpu_t *cpu = hal_cpu_self();
    fthread_t *t = cpu ? cpu->current_thread : NULL;
    if (t && (!f || t->flow == f)) {
        finte_sched_preempt_thread(t);
    }
}

int finte_sched_active(void)
{
    return batch_active();
}

int finte_sched_cpu_has_work(void)
{
    fcpu_t *cpu = hal_cpu_self();
    uint64_t flags = runq_lock(cpu);
    int has = cpu->runq[0] != NULL || cpu->runq[1] != NULL;
    runq_unlock(cpu, flags);
    return has;
}

/* Move a Flow's Thread to another CPU. Ready Threads are removed from one
 * queue and inserted on the target; running/blocked/sleeping Threads change
 * affinity and use it on their next enqueue. */
int finte_sched_migrate(fflow_t *f, uint32_t target)
{
    if (!f || !f->in_use) {
        return FINTE_ERR_INVAL;
    }
    fthread_t *t = f->thread;
    if (!t || !t->in_use) {
        return FINTE_ERR_NOENT;
    }
    if (f->mode == FINTE_FLOW_MODE_PARALLEL) {
        for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
            if (f->threads[i]) {
                f->threads[i]->cpu = target;
            }
        }
    }
    fcpu_t *to = hal_cpu_slot(target);
    if (!to || !to->online) {
        return FINTE_ERR_NOENT;
    }
    uint64_t flags = state_lock();
    if (t->cpu == target) {
        state_unlock(flags);
        return 0;
    }
    fcpu_t *from = hal_cpu_slot(t->cpu);
    if (t->queued && from) {
        uint64_t qf = runq_lock(from);
        runq_remove_locked(from, t);
        t->queued = 0;
        runq_unlock(from, qf);
    }
    t->cpu = target;
    if (t->state == FINTE_THREAD_READY) {
        enqueue_locked(t);
    }
    to->migrations++;
    state_unlock(flags);
    if (batch_active()) {
        hal_cpu_wake(target);
    }
    return 0;
}

/* Take one ready Thread from another CPU without touching the global state
 * lock. The Thread is handed directly to the caller for execution. */
static fthread_t *steal_one(fcpu_t *self)
{
    uint32_t n = hal_cpu_count();
    uint64_t sf = state_lock();
    for (uint32_t k = 1; k < n; k++) {
        fcpu_t *victim = hal_cpu_slot((self->id + k) % n);
        if (!victim || victim == self || !victim->online) {
            continue;
        }
        uint64_t flags = runq_lock(victim);
        fthread_t *t = runq_take_locked(victim);
        if (t && t->flow && t->flow->stats.slices == 0) {
            runq_push_locked(victim, t);
            t = NULL;
        }
        if (t) {
            t->queued = 0;
            t->cpu = self->id;
            self->steals++;
        }
        runq_unlock(victim, flags);
        if (t) {
            state_unlock(sf);
            return t;
        }
    }
    state_unlock(sf);
    return NULL;
}

void finte_sched_reset(void)
{
    uint64_t flags = state_lock();
    batch_set(0);
    for (uint32_t i = 0; i < FINTE_MAX_CPUS; i++) {
        fcpu_t *cpu = hal_cpu_slot(i);
        if (!cpu) {
            continue;
        }
        uint64_t qf = runq_lock(cpu);
        cpu->runq[0] = NULL;
        cpu->runq[1] = NULL;
        cpu->runq_tail[0] = NULL;
        cpu->runq_tail[1] = NULL;
        __atomic_store_n(&cpu->current, (fflow_t *)0, __ATOMIC_RELEASE);
        __atomic_store_n(&cpu->current_thread, (fthread_t *)0,
                         __ATOMIC_RELEASE);
        cpu->need_resched = 0;
        runq_unlock(cpu, qf);
    }
    state_unlock(flags);
}

int finte_run_status(void)
{
    return finte_core.status;
}

static void finish_ready(fthread_t *t)
{
    fflow_t *f = t->flow;
    if (!f) {
        return;
    }
    uint32_t fuel = __atomic_load_n(&f->fuel, __ATOMIC_ACQUIRE);
    if (fuel == 0) {
        finte_sched_throttle_thread(t);
    } else {
        finte_sched_enqueue_thread(t);
    }
}

static void finish_dead(fthread_t *t)
{
    fflow_t *f = t->flow;
    if (t->ctx) {
        hal_ctx_destroy(t->ctx);
        t->ctx = NULL;
    }
    fhandle_t self = f ? f->self : FINTE_HANDLE_NONE;
    finte_thread_release(t);
    if (finte_handle_valid(self)) {
        finte_node_unref(self);
    }
}

/* Indexed by FINTE_THREAD_*; blocked/sleeping Threads stay where they are. */
static void (*const finish_ops[])(fthread_t *) = {
    [FINTE_THREAD_READY] = finish_ready,
    [FINTE_THREAD_DEAD] = finish_dead,
};

static void run_thread(fcpu_t *cpu, fthread_t *t)
{
    fflow_t *f = t->flow;
    if (!f) {
        return;
    }
    __atomic_store_n(&cpu->current, f, __ATOMIC_RELEASE);
    __atomic_store_n(&cpu->current_thread, t, __ATOMIC_RELEASE);
    uint64_t sf = state_lock();
    if (f->terminating) {
        if (t->wait_chan) {
            wait_list_remove_locked(t);
        }
        if (t->state == FINTE_THREAD_SLEEPING) {
            sleep_list_remove_locked(t);
        }
        t->blocking = 0;
        t->wake_pending = 0;
        t->state = FINTE_THREAD_DEAD;
        state_unlock(sf);
        finte_proc_pipe_remove_thread(t);
        finte_flow_thread_terminated(t, f->terminate_code);
        finish_dead(t);
        __atomic_store_n(&cpu->current, (fflow_t *)0, __ATOMIC_RELEASE);
        __atomic_store_n(&cpu->current_thread, (fthread_t *)0,
                         __ATOMIC_RELEASE);
        return;
    }
    if (f->suspended) {
        t->state = FINTE_THREAD_SUSPENDED;
        t->suspended_ready = 1;
        t->queued = 0;
        if (f->mode == FINTE_FLOW_MODE_SERIAL && f->serial_scheduled == t) {
            f->serial_scheduled = NULL;
        }
        finte_flow_refresh_state(f);
        state_unlock(sf);
        __atomic_store_n(&cpu->current, (fflow_t *)0, __ATOMIC_RELEASE);
        __atomic_store_n(&cpu->current_thread, (fthread_t *)0,
                         __ATOMIC_RELEASE);
        return;
    }
    uint32_t q = t->quantum ? t->quantum : FINTE_FUEL_QUANTUM;
    uint32_t fuel = __atomic_load_n(&f->fuel, __ATOMIC_ACQUIRE);
    if (fuel == 0) {
        t->state = FINTE_THREAD_THROTTLED;
        if (f->mode == FINTE_FLOW_MODE_SERIAL && f->serial_scheduled == t) {
            f->serial_scheduled = NULL;
        }
        t->next_throttle = finte_core.throttle;
        finte_core.throttle = t;
        finte_flow_refresh_state(f);
        state_unlock(sf);
        __atomic_store_n(&cpu->current, (fflow_t *)0, __ATOMIC_RELEASE);
        __atomic_store_n(&cpu->current_thread, (fthread_t *)0,
                         __ATOMIC_RELEASE);
        return;
    }
    if (q > fuel) {
        q = fuel;
    }
    __atomic_sub_fetch(&f->fuel, q, __ATOMIC_ACQ_REL);
    __atomic_add_fetch(&f->running_threads, 1, __ATOMIC_ACQ_REL);
    t->queued = 0;
    t->state = FINTE_THREAD_RUNNING;
    f->state = FINTE_FLOW_RUNNING;
    state_unlock(sf);

    cpu->switches++;
    __atomic_fetch_add(&f->stats.fuel_used, q, __ATOMIC_RELAXED);
    __atomic_fetch_add(&f->stats.slices, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&finte_core.stats.fuel_burned, q, __ATOMIC_RELAXED);

    uint64_t c0 = hal_cycles();
    __atomic_fetch_add(&finte_core.stats.context_switches, 1,
                       __ATOMIC_RELAXED);
    hal_timer_start_cpu();
    hal_ctx_switch(cpu->sched_ctx, t->ctx);
    hal_timer_stop_cpu();
    t->cycles += hal_cycles() - c0;

    int terminate_now = 0;
    sf = state_lock();
    if (f->mode == FINTE_FLOW_MODE_SERIAL && f->serial_scheduled == t) {
        f->serial_scheduled = NULL;
    }
    __atomic_sub_fetch(&f->running_threads, 1, __ATOMIC_ACQ_REL);
    if (t->state == FINTE_THREAD_DEAD) {
        /* Thread exit already unlinked/finalized the Flow. */
    } else if (f->terminating) {
        if (t->wait_chan) {
            wait_list_remove_locked(t);
        }
        if (t->state == FINTE_THREAD_SLEEPING) {
            sleep_list_remove_locked(t);
        }
        t->blocking = 0;
        t->wake_pending = 0;
        t->state = FINTE_THREAD_DEAD;
        terminate_now = 1;
    } else if (f->suspended && t->state == FINTE_THREAD_READY) {
        t->state = FINTE_THREAD_SUSPENDED;
        t->suspended_ready = 1;
        t->queued = 0;
        finte_flow_refresh_state(f);
    } else if (t->blocking) {
        t->blocking = 0;
        if (t->wake_pending) {
            t->wake_pending = 0;
            enqueue_locked(t);
        } else if (t->state == FINTE_THREAD_RUNNING) {
            t->state = FINTE_THREAD_BLOCKED;
            finte_flow_refresh_state(f);
        }
    }
    state_unlock(sf);

    if (terminate_now) {
        finte_proc_pipe_remove_thread(t);
        finte_flow_thread_terminated(t, f->terminate_code);
        finish_dead(t);
        __atomic_store_n(&cpu->current, (fflow_t *)0, __ATOMIC_RELEASE);
        __atomic_store_n(&cpu->current_thread, (fthread_t *)0,
                         __ATOMIC_RELEASE);
        return;
    }
    if (t->state == FINTE_THREAD_DEAD) {
        if (f->in_use && f->mode == FINTE_FLOW_MODE_SERIAL) {
            sf = state_lock();
            finte_sched_serial_schedule_locked(f);
            state_unlock(sf);
        }
        finish_dead(t);
    } else {
        if (t->state < FINTE_ARRAY_SIZE(finish_ops) &&
            finish_ops[t->state]) {
            finish_ops[t->state](t);
        }
        if (f->in_use && f->mode == FINTE_FLOW_MODE_SERIAL &&
            !f->suspended && !f->terminating) {
            sf = state_lock();
            finte_sched_serial_schedule_locked(f);
            state_unlock(sf);
        }
    }
    __atomic_store_n(&cpu->current, (fflow_t *)0, __ATOMIC_RELEASE);
    __atomic_store_n(&cpu->current_thread, (fthread_t *)0,
                     __ATOMIC_RELEASE);
}

static void sched_loop(fcpu_t *cpu, int owner)
{
    for (;;) {
        /* A non-owner CPU must park before touching run queues or core state
         * once the batch is over; the owner waits for every AP to park before
         * returning from finte_run()/resetting core state. */
        if (!owner && !batch_active()) {
            __atomic_store_n(&cpu->idle, 1, __ATOMIC_RELEASE);
            hal_cpu_idle();
            __atomic_store_n(&cpu->idle, 0, __ATOMIC_RELEASE);
            continue;
        }
        fthread_t *t = runq_pop_cpu(cpu);
        if (!t && 0) {
            t = steal_one(cpu);
        }
        if (t) {
            run_thread(cpu, t);
            continue;
        }
        if (throttle_refill()) {
            continue;
        }
        if (wake_sleepers()) {
            continue;
        }
        if (finte_core.sleepers) {
            uint64_t wait = next_sleep_ns();
            if (wait == 0) {
                wait = 1;
            }
            if (wait > 1000000ull) {
                wait = 1000000ull;
            }
            hal_idle(wait);
            continue;
        }
        if (any_running_or_queued()) {
            hal_idle(50000ull);
            continue;
        }
        if (any_blocked()) {
            if (owner) {
                finte_core.stats.deadlocks++;
                finte_core.status = FINTE_ERR_DEADLOCK;
                hal_watchdog_strike("scheduler deadlock");
            }
        }
        if (owner) {
            break;
        }
        __atomic_store_n(&cpu->idle, 1, __ATOMIC_RELEASE);
        hal_cpu_idle();
        __atomic_store_n(&cpu->idle, 0, __ATOMIC_RELEASE);
    }
}

void finte_run(void)
{
    if (batch_active()) {
        return;
    }
    if (hal_cpu_self()->id != 0) {
        return;
    }
    batch_set(1);
    finte_core.status = FINTE_OK;
    fcpu_t *cpu = hal_cpu_self();
    cpu->sched_ctx = hal_ctx_self();
    hal_irq_disable();
    wake_queued();
    hal_cpu_wake_all();
    sched_loop(cpu, 1);
    batch_set(0);
    /* Wait until every online AP has parked outside the run-queue/core paths
     * before returning: callers may immediately reset or repurpose core state. */
    for (uint32_t i = 0; i < FINTE_MAX_CPUS; i++) {
        fcpu_t *peer = hal_cpu_slot(i);
        if (!peer || peer == cpu || !peer->online) {
            continue;
        }
        while (!__atomic_load_n(&peer->idle, __ATOMIC_ACQUIRE)) {
            hal_idle(1000ull);
        }
    }
    finte_proc_reap_orphans();
    hal_irq_enable();
}

void finte_sched_ap_run(void)
{
    fcpu_t *cpu = hal_cpu_self();
    cpu->sched_ctx = hal_ctx_self();
    hal_irq_disable();
    for (;;) {
        sched_loop(cpu, 0);
    }
}
