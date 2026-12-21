#ifndef FINTE_USER_SYNC_H
#define FINTE_USER_SYNC_H

/* Native user-space synchronization primitives.
 *
 * Designed for sibling native Threads sharing one Flow address space. All
 * operations are process-local; wait loops call thread_yield() so a peer
 * Thread can run even on a single CPU, while atomic acquire/release
 * operations provide space between CPUs. Mutexes are non-recursive and
 * condition variables require callers to hold the associated mutex while
 * testing/setting predicates and signaling/waiting. */
typedef struct finte_mutex {
    volatile unsigned int state;
} finte_mutex_t;

typedef struct finte_sem {
    volatile unsigned int count;
} finte_sem_t;

typedef struct finte_cond {
    volatile unsigned int seq;
} finte_cond_t;

void finte_mutex_init(finte_mutex_t *m);
int finte_mutex_trylock(finte_mutex_t *m);
void finte_mutex_lock(finte_mutex_t *m);
void finte_mutex_unlock(finte_mutex_t *m);

void finte_sem_init(finte_sem_t *s, unsigned count);
void finte_sem_wait(finte_sem_t *s);
void finte_sem_post(finte_sem_t *s);

void finte_cond_init(finte_cond_t *c);
void finte_cond_wait(finte_cond_t *c, finte_mutex_t *m);
void finte_cond_signal(finte_cond_t *c);
void finte_cond_broadcast(finte_cond_t *c);

#endif /* FINTE_USER_SYNC_H */
