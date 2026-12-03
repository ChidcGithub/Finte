/* Scheduler-backed futex contention test.
 *
 * Waiters block on FUTEX_WAIT with word=0. The main thread wakes them without
 * changing the word, so a polling implementation cannot pass: it would stay
 * asleep for its full timeout. The test also checks value mismatch, timeout,
 * and that FUTEX_WAKE(1) wakes exactly one of two waiters.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define FUTEX_WAIT 0
#define FUTEX_WAKE 1

static atomic_int futex_word;
static atomic_int waiters_ready;
static atomic_int waiters_done;
static atomic_int waiter_rc;

static void sleep_ms(long ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0) {
    }
}

static long futex_wait(int *addr, int expected, struct timespec *timeout)
{
    return syscall(SYS_futex, addr, FUTEX_WAIT, expected, timeout, NULL, 0);
}

static long futex_wake(int *addr, int count)
{
    return syscall(SYS_futex, addr, FUTEX_WAKE, count, NULL, NULL, 0);
}

static void *waiter(void *arg)
{
    (void)arg;
    atomic_fetch_add(&waiters_ready, 1);
    long rc = futex_wait((int *)&futex_word, 0, NULL);
    if (rc != 0) {
        atomic_store(&waiter_rc, (int)rc);
    }
    atomic_fetch_add(&waiters_done, 1);
    return NULL;
}

static int wait_done(int want, long limit_ms)
{
    for (long i = 0; i < limit_ms && atomic_load(&waiters_done) < want; i++) {
        sleep_ms(1);
    }
    return atomic_load(&waiters_done);
}

int main(void)
{
    /* No waiter registered yet. */
    long wake_none = futex_wake((int *)&futex_word, 1);
    if (wake_none != 0) {
        printf("futex empty wake=%ld\n", wake_none);
        return 1;
    }

    errno = 0;
    long mismatch = futex_wait((int *)&futex_word, 1, NULL);
    if (mismatch != -1 || errno != EAGAIN) {
        printf("futex mismatch rc=%ld errno=%d\n", mismatch, errno);
        return 1;
    }

    struct timespec timeout;
    timeout.tv_sec = 0;
    timeout.tv_nsec = 50 * 1000000L;
    errno = 0;
    long timed = futex_wait((int *)&futex_word, 0, &timeout);
    if (timed != -1 || errno != ETIMEDOUT) {
        printf("futex timeout rc=%ld errno=%d\n", timed, errno);
        return 1;
    }
    if (futex_wake((int *)&futex_word, 1) != 0) {
        printf("futex stale waiter after timeout\n");
        return 1;
    }

    pthread_t th[2];
    for (int i = 0; i < 2; i++) {
        if (pthread_create(&th[i], NULL, waiter, NULL) != 0) {
            printf("futex pthread_create failed\n");
            return 1;
        }
    }
    while (atomic_load(&waiters_ready) < 2) {
        sched_yield();
    }
    sleep_ms(100);
    if (atomic_load(&waiters_done) != 0) {
        printf("futex waiter returned before wake\n");
        return 1;
    }

    long first = futex_wake((int *)&futex_word, 1);
    if (first != 1) {
        printf("futex first wake=%ld\n", first);
        return 1;
    }
    if (wait_done(1, 500) != 1) {
        printf("futex first waiter did not wake\n");
        return 1;
    }
    if (atomic_load(&waiters_done) != 1) {
        printf("futex one wake woke both waiters\n");
        return 1;
    }

    long second = futex_wake((int *)&futex_word, 1);
    if (second != 1) {
        printf("futex second wake=%ld\n", second);
        return 1;
    }
    if (wait_done(2, 500) != 2) {
        printf("futex second waiter did not wake\n");
        return 1;
    }
    for (int i = 0; i < 2; i++) {
        if (pthread_join(th[i], NULL) != 0) {
            printf("futex pthread_join failed\n");
            return 1;
        }
    }
    int rc = atomic_load(&waiter_rc);
    int value = atomic_load(&futex_word);
    printf("futex empty=%ld mismatch=%ld timeout=%ld waiters=2 value=%d\n",
           wake_none, mismatch, timed, value);
    if (rc != 0 || value != 0) {
        printf("futex wait/wake mismatch rc=%d value=%d\n", rc, value);
        return 1;
    }
    printf("futex wait/wake: OK\n");
    return 0;
}
