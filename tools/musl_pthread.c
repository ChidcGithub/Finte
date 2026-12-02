/* Validation of clone(CLONE_VM|...)/futex through real musl pthreads. */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

static int value;

static void *worker(void *arg)
{
    value = 42;
    return (void *)((uintptr_t)arg + 7);
}

int main(void)
{
    pthread_t t;
    void *ret = 0;
    if (pthread_create(&t, 0, worker, (void *)35) != 0) {
        printf("thread create failed\n");
        return 2;
    }
    if (pthread_join(t, &ret) != 0) {
        printf("thread join failed\n");
        return 3;
    }
    printf("pthread value=%d ret=%ld\n", value, (long)ret);
    return 0;
}
