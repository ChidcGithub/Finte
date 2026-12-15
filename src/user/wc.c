/* wc-style native app using the Finte user library. */
#include <stdio.h>

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "hello.txt";
    FILE *file = fopen(path, "r");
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
        fclose(file);
        return 1;
    }
    fclose(file);
    printf("wc: %s lines=%lu words=%lu bytes=%lu\n",
           path, lines, words, bytes);
    return 0;
}
