/* Validation program for the Linux static-pie personality.
 *
 * Built with the real musl toolchain (musl-gcc -static-pie).  It exercises
 * FS-based TLS, brk/mmap-backed malloc, clock_gettime, getrandom, getpid and
 * writev without any Finte-specific headers or syscall wrappers. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static _Thread_local int tls_value = 41;

int main(int argc, char **argv)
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

    int fd = open("/hello.txt", O_RDONLY);
    if (fd < 0) {
        return 5;
    }
    char file_buf[32];
    ssize_t file_n = read(fd, file_buf, sizeof(file_buf) - 1);
    if (file_n <= 0) {
        return 6;
    }
    file_buf[file_n] = 0;

    int map_fd = open("/hello.txt", O_RDONLY);
    struct stat st;
    if (map_fd < 0 || fstat(map_fd, &st) != 0 || st.st_size <= 0) {
        return 7;
    }
    char *mapped = mmap(0, (size_t)st.st_size, PROT_READ, MAP_PRIVATE,
                        map_fd, 0);
    if (mapped == MAP_FAILED) {
        return 8;
    }
    int map_ok = mapped[0] == file_buf[0];

    printf("hello from musl pid=%d tls=%d heap=%u clock=%ld rnd=%u "
           "file=%ld size=%lld read0=%c map0=%c argc=%d arg0=%s arg1=%s\n",
           (int)getpid(), tls_value, (unsigned)heap[123],
           (long)ts.tv_sec, (unsigned)rnd[0], (long)file_n,
           (long long)st.st_size, file_buf[0], mapped[0], argc,
           argc > 0 ? argv[0] : "-", argc > 1 ? argv[1] : "-");
    (void)map_ok;
    munmap(mapped, (size_t)st.st_size);
    close(map_fd);
    close(fd);
    free(heap);
    fflush(stdout);
    return 0;
}
