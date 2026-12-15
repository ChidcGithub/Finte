/* wc-style native app using the Finte user library. */
#include <stdio.h>

int main(int argc, char **argv)
{
    int from_stdin = argc <= 1;
    const char *path = from_stdin ? "stdin" : argv[1];
    FILE *file = from_stdin ? stdin : fopen(path, "r");
    if (!file) {
        printf("wc: %s: open failed\n", path);
        return 1;
    }
    unsigned long lines = 0;
    unsigned long words = 0;
    unsigned long bytes = 0;
    int in_word = 0;
    int c;
    while ((c = fgetc(file)) != EOF) {
        bytes++;
        if (c == '\n') {
            lines++;
        }
        int space = c == ' ' || (c >= '\t' && c <= '\r');
        if (space) {
            in_word = 0;
        } else if (!in_word) {
            in_word = 1;
            words++;
        }
    }
    if (ferror(file)) {
        printf("wc: %s: read failed\n", path);
        if (!from_stdin) {
            fclose(file);
        }
        return 1;
    }
    if (!from_stdin && fclose(file) != 0) {
        printf("wc: %s: read failed\n", path);
        return 1;
    }
    printf("wc: %s lines=%lu words=%lu bytes=%lu\n",
           path, lines, words, bytes);
    return 0;
}
