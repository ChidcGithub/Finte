/* SMP stress stage shared by x86_64 and arm64 QEMU boot tests.
 *
 * Creates four parallel Flows with two Threads each. Every Flow owns a pair
 * of capacity-1 channels (round-trip request/ack) and an arena. Both Threads
 * repeatedly allocate/free arena blocks and PMM pages, duplicate/drop their
 * arena capability and yield, while the primary/worker pair exchanges blocking
 * channel messages. The deterministic counters let callers verify progress,
 * CPU distribution and that lockdep observed no ordering violation. */
#include "finte/finte.h"
#include "finte/lockdep.h"
#include "finte/stress.h"
#include "finte/verb.h"

#define STRESS_FLOWS 4u
#define STRESS_ITERS 24u

static volatile uint32_t g_stress_done;
static volatile uint32_t g_stress_errors;
static volatile uint32_t g_stress_roundtrips;
static volatile uint32_t g_stress_messages;
static volatile uint32_t g_stress_allocs;
static volatile uint32_t g_stress_caps;
static volatile uint32_t g_stress_pages;
static volatile uint32_t g_stress_cpu_mask;
static uint32_t g_stress_args[STRESS_FLOWS];

static void stress_error(void)
{
    __atomic_add_fetch(&g_stress_errors, 1, __ATOMIC_RELAXED);
}

static void stress_cpu_mark(void)
{
    fcpu_t *cpu = hal_cpu_self();
    if (cpu && cpu->id < 32u) {
        __atomic_or_fetch(&g_stress_cpu_mask, 1u << cpu->id,
                          __ATOMIC_RELAXED);
    }
}

static void stress_pmm_iter(void)
{
    volatile uint64_t *page = (volatile uint64_t *)hal_pages_alloc(4096);
    if (!page) {
        stress_error();
        return;
    }
    fcpu_t *cpu = hal_cpu_self();
    uint64_t marker = 0x5A5A000000000000ull | (uint64_t)(cpu ? cpu->id : 0);
    *page = marker;
    if (*page != marker) {
        stress_error();
    }
    hal_pages_free((void *)page, 4096);
    __atomic_add_fetch(&g_stress_pages, 1, __ATOMIC_RELAXED);
}

static void stress_arena_iter(fflow_t *f)
{
    uint64_t off = 0;
    if (finte_failed(fx_arena_alloc(f, 2, 64, 16, &off))) {
        stress_error();
    } else {
        if (finte_failed(fx_arena_free(f, 2, off))) {
            stress_error();
        }
        __atomic_add_fetch(&g_stress_allocs, 1, __ATOMIC_RELAXED);
    }
    fret_t dup = fx_cap_dup(f, 2, FINTE_R_READ | FINTE_R_WRITE);
    if (finte_failed(dup) || dup.value >= FINTE_MAX_CAPS) {
        stress_error();
    } else {
        int slot = (int)dup.value;
        if (finte_failed(fx_cap_drop(f, (uint16_t)slot))) {
            stress_error();
        }
        __atomic_add_fetch(&g_stress_caps, 1, __ATOMIC_RELAXED);
    }
}

static void stress_worker(fflow_t *f, void *arg, int primary)
{
    (void)arg;
    stress_cpu_mark();
    for (uint32_t i = 0; i < STRESS_ITERS; i++) {
        stress_pmm_iter();
        stress_arena_iter(f);
        uint32_t value = i + 1u;
        if (primary) {
            if (finte_failed(fx_send(f, 0, 0x100u, &value, sizeof(value)))) {
                stress_error();
            } else {
                __atomic_add_fetch(&g_stress_messages, 1, __ATOMIC_RELAXED);
            }
            fmsg_t msg;
            finte_memset(&msg, 0, sizeof(msg));
            if (finte_failed(fx_recv(f, 1, &msg)) || msg.len != sizeof(value)) {
                stress_error();
            } else {
                uint32_t got = 0;
                finte_memcpy(&got, msg.data, sizeof(got));
                if (got != value) {
                    stress_error();
                } else {
                    __atomic_add_fetch(&g_stress_roundtrips, 1,
                                       __ATOMIC_RELAXED);
                }
            }
        } else {
            fmsg_t msg;
            finte_memset(&msg, 0, sizeof(msg));
            if (finte_failed(fx_recv(f, 0, &msg)) || msg.len != sizeof(value)) {
                stress_error();
            } else {
                uint32_t got = 0;
                finte_memcpy(&got, msg.data, sizeof(got));
                if (got != value) {
                    stress_error();
                }
            }
            if (finte_failed(fx_send(f, 1, 0x200u, &value, sizeof(value)))) {
                stress_error();
            } else {
                __atomic_add_fetch(&g_stress_messages, 1, __ATOMIC_RELAXED);
            }
        }
        if ((i & 3u) == 3u) {
            fx_yield(f);
        }
    }
    stress_cpu_mark();
    __atomic_add_fetch(&g_stress_done, 1, __ATOMIC_RELAXED);
}

static void stress_primary_entry(fflow_t *f)
{
    stress_worker(f, NULL, 1);
}

static void stress_thread_entry(fflow_t *f, void *arg)
{
    stress_worker(f, arg, 0);
}

static const fprogram_t g_stress_program = {
    "smp-stress", stress_primary_entry, 8192
};

int finte_smp_stress_run(fsmp_stress_result_t *out)
{
    fsmp_stress_result_t local;
    if (!out) {
        out = &local;
    }
    finte_memset(out, 0, sizeof(*out));
    g_stress_done = 0;
    g_stress_errors = 0;
    g_stress_roundtrips = 0;
    g_stress_messages = 0;
    g_stress_allocs = 0;
    g_stress_caps = 0;
    g_stress_pages = 0;
    g_stress_cpu_mask = 0;

    uint32_t ncpu = hal_cpu_count();
    if (ncpu == 0) {
        ncpu = 1;
    }
    uint32_t errors = 0;
    fhandle_t flows[STRESS_FLOWS];
    for (uint32_t i = 0; i < STRESS_FLOWS; i++) {
        flows[i] = FINTE_HANDLE_NONE;
    }
    for (uint32_t i = 0; i < STRESS_FLOWS && errors == 0; i++) {
        fhandle_t a = finte_channel_create("stress-a", 1);
        fhandle_t b = finte_channel_create("stress-b", 1);
        fhandle_t ar = finte_arena_create("stress", 16u * 1024u);
        fhandle_t fl = finte_flow_create_mode("stress", &g_stress_program,
                                              8192, FINTE_PERSONA_NATIVE,
                                              FINTE_FLOW_MODE_PARALLEL);
        fflow_t *ff = finte_flow_lookup(fl);
        if (!finte_handle_valid(a) || !finte_handle_valid(b) ||
            !finte_handle_valid(ar) || !ff) {
            errors++;
            break;
        }
        flows[i] = fl;
        ff->thread->cpu = i % ncpu;
        if (finte_cap_install(ff, a, FINTE_R_SEND | FINTE_R_RECV) != 0 ||
            finte_cap_install(ff, b, FINTE_R_SEND | FINTE_R_RECV) != 1 ||
            finte_cap_install(ff, ar, FINTE_R_READ | FINTE_R_WRITE) != 2) {
            errors++;
            break;
        }
        g_stress_args[i] = i;
        if (finte_failed(finte_flow_thread_create(
                fl, "stress-w", stress_thread_entry, &g_stress_args[i], 0,
                (i + 1u) % ncpu, NULL))) {
            errors++;
            break;
        }
    }
    if (errors == 0) {
        for (uint32_t i = 0; i < STRESS_FLOWS; i++) {
            if (finte_failed(finte_flow_start(flows[i]))) {
                errors++;
                break;
            }
        }
    }

    uint32_t v0 = finte_lockdep_violations();
    if (errors == 0) {
        finte_run();
    }
    uint32_t v1 = finte_lockdep_violations();
    uint32_t expected_rt = STRESS_FLOWS * STRESS_ITERS;
    uint32_t expected_each = STRESS_FLOWS * 2u * STRESS_ITERS;
    uint32_t expected_msgs = expected_rt * 2u;
    uint32_t cpus = 0;
    for (uint32_t i = 0; i < 32u; i++) {
        if (g_stress_cpu_mask & (1u << i)) {
            cpus++;
        }
    }
    uint32_t min_cpus = ncpu >= 2 ? 2u : 1u;

    out->flows = STRESS_FLOWS;
    out->workers = STRESS_FLOWS * 2u;
    out->roundtrips = g_stress_roundtrips;
    out->messages = g_stress_messages;
    out->allocs = g_stress_allocs;
    out->caps = g_stress_caps;
    out->pages = g_stress_pages;
    out->cpus = cpus;
    out->errors = g_stress_errors + errors;
    out->lockdep_violations = v1 >= v0 ? v1 - v0 : v1;

    int ok = errors == 0 && g_stress_errors == 0 &&
             g_stress_done == STRESS_FLOWS * 2u &&
             g_stress_roundtrips == expected_rt &&
             g_stress_messages == expected_msgs &&
             g_stress_allocs == expected_each &&
             g_stress_caps == expected_each &&
             g_stress_pages == expected_each &&
             cpus >= min_cpus && v1 == v0;
    for (uint32_t i = 0; i < STRESS_FLOWS; i++) {
        if (finte_flow_alive(flows[i])) {
            ok = 0;
        }
    }
    finte_reset();
    return ok ? 0 : -1;
}

int finte_smp_stress_run_sustained(uint32_t rounds,
                                   fsmp_stress_result_t *out)
{
    if (!out || rounds == 0) {
        return -1;
    }
    fsmp_stress_result_t acc;
    finte_memset(&acc, 0, sizeof(acc));
    uint32_t max_cpus = 0;
    int failed = 0;
    for (uint32_t r = 0; r < rounds; r++) {
        fsmp_stress_result_t one;
        if (finte_smp_stress_run(&one) != 0) {
            failed = 1;
        }
        acc.flows += one.flows;
        acc.workers += one.workers;
        acc.roundtrips += one.roundtrips;
        acc.messages += one.messages;
        acc.allocs += one.allocs;
        acc.caps += one.caps;
        acc.pages += one.pages;
        acc.errors += one.errors;
        acc.lockdep_violations += one.lockdep_violations;
        if (one.cpus > max_cpus) {
            max_cpus = one.cpus;
        }
    }
    acc.cpus = max_cpus;
    *out = acc;
    return failed ? -1 : 0;
}
