/* Validation program for the Linux static-pie personality.
 *
 * Built with the real musl toolchain (musl-gcc -static-pie).  It exercises
 * FS-based TLS, brk/mmap-backed malloc, clock_gettime, getrandom, getpid and
 * writev without any Finte-specific headers or syscall wrappers. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>

static _Thread_local int tls_value = 41;

int main(void)
{
    unsigned char *heap = malloc(64 * 1024);
    if (!heap) {
        return 2;
    }
    memset(heap, 0xA5, 64 * 1024);

    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 3;
    }
    unsigned char rnd[8];
    if (getrandom(rnd, sizeof(rnd), 0) != (ssize_t)sizeof(rnd)) {
        return 4;
    }

    printf("hello from musl pid=%d tls=%d heap=%u clock=%ld rnd=%u\n",
           (int)getpid(), tls_value, (unsigned)heap[123],
           (long)ts.tv_sec, (unsigned)rnd[0]);
    free(heap);
    fflush(stdout);
    return 0;
}
