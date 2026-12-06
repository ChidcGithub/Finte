/* wc-style native app using the Finte user library. */
#include <stdio.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "hello.txt";
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        printf("wc: %s: open failed\n", path);
        return 1;
    }
    unsigned long lines = 0;
    unsigned long words = 0;
    unsigned long bytes = 0;
    int in_word = 0;
    char buf[256];
    for (;;) {
        long n = read(fd, buf, sizeof(buf));
        if (n < 0) {
            printf("wc: %s: read failed\n", path);
            close(fd);
            return 1;
        }
        if (n == 0) {
            break;
        }
        bytes += (unsigned long)n;
        for (long i = 0; i < n; i++) {
            char c = buf[i];
            if (c == '\n') {
                lines++;
            }
            int space = c == ' ' || c == '\t' || c == '\r' || c == '\n';
            if (space) {
                in_word = 0;
            } else if (!in_word) {
                in_word = 1;
                words++;
            }
        }
    }
    close(fd);
    printf("wc: %s lines=%lu words=%lu bytes=%lu\n",
           path, lines, words, bytes);
    return 0;
}
