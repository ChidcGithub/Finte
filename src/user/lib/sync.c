#include <sync.h>
#include <thread.h>

void finte_mutex_init(finte_mutex_t *m)
{
    if (m) {
        __atomic_store_n(&m->state, 0, __ATOMIC_RELEASE);
    }
}

int finte_mutex_trylock(finte_mutex_t *m)
{
    if (!m) {
        return -1;
    }
    unsigned int expected = 0;
    return __atomic_compare_exchange_n(&m->state, &expected, 1, 0,
                                       __ATOMIC_ACQUIRE,
                                       __ATOMIC_RELAXED)
               ? 0
               : -1;
}

void finte_mutex_lock(finte_mutex_t *m)
{
    if (!m) {
        return;
    }
    while (finte_mutex_trylock(m) != 0) {
        thread_yield();
    }
}

void finte_mutex_unlock(finte_mutex_t *m)
{
    if (m) {
        __atomic_store_n(&m->state, 0, __ATOMIC_RELEASE);
    }
}

void finte_sem_init(finte_sem_t *s, unsigned count)
{
    if (s) {
        __atomic_store_n(&s->count, count, __ATOMIC_RELEASE);
    }
}

void finte_sem_wait(finte_sem_t *s)
{
    if (!s) {
        return;
    }
    for (;;) {
        unsigned int cur = __atomic_load_n(&s->count, __ATOMIC_ACQUIRE);
        if (cur != 0) {
            unsigned int next = cur - 1u;
            if (__atomic_compare_exchange_n(&s->count, &cur, next, 0,
                                            __ATOMIC_ACQ_REL,
                                            __ATOMIC_RELAXED)) {
                return;
            }
            continue;
        }
        thread_yield();
    }
}

void finte_sem_post(finte_sem_t *s)
{
    if (s) {
        __atomic_add_fetch(&s->count, 1, __ATOMIC_RELEASE);
    }
}

void finte_cond_init(finte_cond_t *c)
{
    if (c) {
        __atomic_store_n(&c->seq, 0, __ATOMIC_RELEASE);
    }
}

void finte_cond_wait(finte_cond_t *c, finte_mutex_t *m)
{
    if (!c || !m) {
        return;
    }
    unsigned int seq = __atomic_load_n(&c->seq, __ATOMIC_ACQUIRE);
    finte_mutex_unlock(m);
    while (__atomic_load_n(&c->seq, __ATOMIC_ACQUIRE) == seq) {
        thread_yield();
    }
    finte_mutex_lock(m);
}

void finte_cond_signal(finte_cond_t *c)
{
    if (c) {
        __atomic_add_fetch(&c->seq, 1, __ATOMIC_RELEASE);
    }
}

void finte_cond_broadcast(finte_cond_t *c)
{
    finte_cond_signal(c);
}
