/* Lock-order dependency tracker (see finte/lockdep.h). */
#include "finte/lockdep.h"
#include "finte/hal.h"

#define LD_MAX_LOCKS 64u
#define LD_MAX_DEPTH 16u

static const volatile void *g_lock_ids[LD_MAX_LOCKS];
static uint32_t g_lock_count;
static uint64_t g_edges[LD_MAX_LOCKS];
static const volatile void *g_held[FINTE_MAX_CPUS][LD_MAX_DEPTH];
static uint32_t g_depth[FINTE_MAX_CPUS];
static volatile int g_ld_lock;
static volatile uint32_t g_violations;
static volatile uint64_t g_acquires;
static const volatile void *g_bad_from;
static const volatile void *g_bad_to;

static void ld_raw_lock(void)
{
    while (__atomic_exchange_n(&g_ld_lock, 1, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(&g_ld_lock, __ATOMIC_RELAXED)) {
#if defined(__aarch64__)
            __asm__ volatile("yield");
#endif
        }
    }
}

static void ld_raw_unlock(void)
{
    __atomic_store_n(&g_ld_lock, 0, __ATOMIC_RELEASE);
}

static uint32_t ld_cpu(void)
{
    fcpu_t *cpu = hal_cpu_self();
    uint32_t id = cpu ? cpu->id : 0;
    return id < FINTE_MAX_CPUS ? id : 0;
}

static int ld_lock_id(const volatile void *lock, int create)
{
    for (uint32_t i = 0; i < g_lock_count; i++) {
        if (g_lock_ids[i] == lock) {
            return (int)i;
        }
    }
    if (!create || g_lock_count >= LD_MAX_LOCKS) {
        return -1;
    }
    g_lock_ids[g_lock_count] = lock;
    return (int)g_lock_count++;
}

static int ld_reaches(int from, int target)
{
    if (from == target) {
        return 1;
    }
    uint64_t seen = 1ull << (unsigned)from;
    uint64_t frontier = seen;
    while (frontier) {
        int bit = __builtin_ctzll(frontier);
        frontier &= frontier - 1u;
        if (bit == target) {
            return 1;
        }
        uint64_t next = g_edges[bit] & ~seen;
        seen |= next;
        frontier |= next;
    }
    return 0;
}

static void ld_violation(const volatile void *from, const volatile void *to)
{
    g_violations++;
    if (!g_bad_from) {
        g_bad_from = from;
        g_bad_to = to;
    }
}

void finte_lockdep_acquire(const volatile void *lock)
{
    uint64_t flags = hal_irq_save();
    ld_raw_lock();
    g_acquires++;
    uint32_t cpu = ld_cpu();
    uint32_t depth = g_depth[cpu];
    int id = ld_lock_id(lock, 1);
    if (id < 0 || depth >= LD_MAX_DEPTH) {
        ld_violation(lock, lock);
    } else {
        if (depth > 0) {
            int prev = ld_lock_id(g_held[cpu][depth - 1u], 0);
            if (prev < 0) {
                ld_violation(g_held[cpu][depth - 1u], lock);
            } else {
                if (prev == id || ld_reaches(id, prev)) {
                    ld_violation(g_held[cpu][depth - 1u], lock);
                }
                g_edges[prev] |= 1ull << (unsigned)id;
            }
        }
        g_held[cpu][depth] = lock;
        g_depth[cpu] = depth + 1u;
    }
    ld_raw_unlock();
    hal_irq_restore(flags);
}

void finte_lockdep_release(const volatile void *lock)
{
    uint64_t flags = hal_irq_save();
    ld_raw_lock();
    uint32_t cpu = ld_cpu();
    uint32_t depth = g_depth[cpu];
    int id = ld_lock_id(lock, 0);
    if (depth == 0 || id < 0 ||
        ld_lock_id(g_held[cpu][depth - 1u], 0) != id) {
        ld_violation(lock, depth ? g_held[cpu][depth - 1u] : lock);
        if (depth > 0 && id >= 0) {
            for (uint32_t k = depth; k > 0; k--) {
                if (ld_lock_id(g_held[cpu][k - 1u], 0) == id) {
                    for (uint32_t j = k - 1u; j + 1u < depth; j++) {
                        g_held[cpu][j] = g_held[cpu][j + 1u];
                    }
                    g_depth[cpu] = depth - 1u;
                    break;
                }
            }
        }
    } else {
        g_depth[cpu] = depth - 1u;
    }
    ld_raw_unlock();
    hal_irq_restore(flags);
}

uint32_t finte_lockdep_violations(void)
{
    return __atomic_load_n(&g_violations, __ATOMIC_ACQUIRE);
}

uint64_t finte_lockdep_acquisitions(void)
{
    return __atomic_load_n(&g_acquires, __ATOMIC_ACQUIRE);
}

uint32_t finte_lockdep_locks(void)
{
    uint64_t flags = hal_irq_save();
    ld_raw_lock();
    uint32_t n = g_lock_count;
    ld_raw_unlock();
    hal_irq_restore(flags);
    return n;
}

void finte_lockdep_release_all(void)
{
    uint64_t flags = hal_irq_save();
    ld_raw_lock();
    uint32_t cpu = ld_cpu();
    g_depth[cpu] = 0;
    ld_raw_unlock();
    hal_irq_restore(flags);
}

uint32_t finte_lockdep_depth(void)
{
    uint64_t flags = hal_irq_save();
    ld_raw_lock();
    uint32_t depth = g_depth[ld_cpu()];
    ld_raw_unlock();
    hal_irq_restore(flags);
    return depth;
}

void finte_lockdep_last_bad(const volatile void **from,
                            const volatile void **to)
{
    if (from) {
        *from = g_bad_from;
    }
    if (to) {
        *to = g_bad_to;
    }
}

int finte_lockdep_self_test(void)
{
    static volatile int a;
    static volatile int b;
    uint64_t flags = hal_irq_save();
    ld_raw_lock();
    uint32_t cpu = ld_cpu();
    int empty = g_depth[cpu] == 0;
    ld_raw_unlock();
    hal_irq_restore(flags);
    if (!empty) {
        return 0;
    }
    uint32_t before = finte_lockdep_violations();
    const volatile void *prev_from = g_bad_from;
    const volatile void *prev_to = g_bad_to;
    finte_lockdep_acquire(&a);
    finte_lockdep_acquire(&b);
    finte_lockdep_release(&b);
    finte_lockdep_release(&a);
    finte_lockdep_acquire(&b);
    finte_lockdep_acquire(&a);
    uint32_t during = finte_lockdep_violations();
    finte_lockdep_release(&a);
    finte_lockdep_release(&b);
    uint32_t after = finte_lockdep_violations();
    int ok = (during == before + 1u) && (after == during);
    flags = hal_irq_save();
    ld_raw_lock();
    int ida = ld_lock_id(&a, 0);
    int idb = ld_lock_id(&b, 0);
    if (ida >= 0 && idb >= 0) {
        uint64_t keep = ~((1ull << (unsigned)ida) |
                          (1ull << (unsigned)idb));
        g_edges[ida] = 0;
        g_edges[idb] = 0;
        for (uint32_t i = 0; i < g_lock_count; i++) {
            g_edges[i] &= keep;
        }
    }
    g_violations = before;
    g_bad_from = prev_from;
    g_bad_to = prev_to;
    ld_raw_unlock();
    hal_irq_restore(flags);
    return ok;
}
